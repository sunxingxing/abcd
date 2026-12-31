// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/cleanup_body.h"
#include "analysis/ssa_fixture.h"
#include "../../../src/source/function_values.h"
#include "../../../src/source/function_tree.h"
#include "../../../src/source/class_self.h"
#include "../../../src/source/class_creator.h"
#include "../../../src/source/class_tree.h"
#include "../../../src/source/family_route_failure.h"
#include "../../../src/source/class_self_order.h"
#include "../../../src/source/class_initializer_file.h"
#include "../../../src/source/closed_class_fields.h"
#include "../../../src/source/instruction_sources.h"
#include "../../../src/source/module_aliases.h"
#include "../../../src/source/tree_constants.h"
#include "../../../src/source/syntax_resolution.h"
#include "../../../src/source/tree_print_tokens.h"
#include "../../../tools/tree_position_json.h"
#include <nlohmann/json.hpp>
#include <sstream>
#include "abcd/abc/call_type.h"
#include "abcd/analysis/value_import.h"
#include "abcd/analysis/value_simplify.h"
#include "abcd/source/capture_preservation.h"
#include "abcd/source/method_context.h"
#include "abcd/source/tree_printer.h"
#include <algorithm>
#include <array>
#include <ranges>
#include <limits>
#include <string>
#include <tuple>

#include <type_traits>

namespace {
using namespace abcd;
using namespace abcd::source;

void CheckPrivateInitializerTree(const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup, const FileFunction& parent,
    const ClassPrivateInstallations& installations) {
  using namespace analysis;
  const auto roles = std::get<MethodRoleIndex>(MethodRoleIndex::Build(file, header, index, lookup));
  const auto sites = std::get<FunctionCreationSites>(FunctionCreationSites::Build(file, header, index, lookup));
  for (const auto& installation : installations.sites) {
    if (const auto* templates = installation.Templates()) {
      const ClassCreator creator{parent};
      const auto& graph = parent.values.graph;
      const auto& origin = graph.origins[graph.ops[installation.Installation().value].origin.value];
      const auto* owner = parent.cleanup->Proof().PrivateNamesAt(origin.original.value_or(origin.pc));
      test::Check(owner != nullptr);
      for (const auto& signature : templates->methods) {
        const auto context = [&](const PrivateMethodSignature& candidate) {
          auto member = ClassTreeContext::PrivateTemplate(parent.input.Identity(), parent.input.Method(),
              index.methods[candidate.target.value].offset, *owner, candidate);
          test::Check(member.has_value());
          return FunctionContext(std::move(*member), creator.ModuleDomain());
        };
        auto wrong = signature;
        ++wrong.slot.value;
        test::Check(std::holds_alternative<ClassInitializerError>(
            ReadClassPrivateFieldSites(parent, context(wrong), installation)));
        auto root = context(signature);
        const auto site = creator.Site(root);
        test::Check(site && site->value == origin.site.value);
        const ParentModuleInput modules{parent.input, *site};
        const GlobalScope globals{};
        const FamilyDestination destination{Strictness::kStrict, &globals, FunctionFragment::kClassMember};
        auto prepared = FamilyPreparation::Read(file, header, index, lookup, roles, sites, std::move(root),
            destination, RecoveryMode::kCompleteOnly, &modules, creator, nullptr, nullptr,
            ClassRootBinding::kBind, {}, FamilyClassMode::kReject, &installation);
        if (const auto* failure = std::get_if<FamilyPrepareFailure>(&prepared)) {
          const auto detail = FamilyRouteFailure(*failure);
          for (const auto& cause : detail.causes.View()) std::cerr << cause.domain << " " << cause.value << "\n";
        }
        test::Check(std::holds_alternative<FamilyPreparation>(prepared));
        auto finished = PreparedFamily::Finish(file, header, index, lookup,
            std::get<FamilyPreparation>(std::move(prepared)), destination, nullptr);
        test::Check(std::holds_alternative<PreparedFamily>(finished));
      }
    }
    const auto instances = InstanceInitializersAt(parent.values.initializers.instances, installation.Creation());
    const auto instance = std::ranges::find(instances, installation.Store(), &ClassInstanceInitializer::store);
    test::Check(instance != instances.end());
    const auto read = [&](const ClassPrivateInstallation* proof) {
      return ReadClassInstanceInitializer(file, header, index, lookup, roles, sites, parent, *instance, nullptr, InputCaptureMode::kClosed, proof);
    };
    const auto refused = read(nullptr);
    const auto& failure = std::get<FunctionInputFailure>(std::get<FunctionFileFailure>(
        std::get<ClassInitializerReadFailure>(refused)));
    test::Check(std::get<SemanticFailure>(failure.cause).kind == SemanticError::kUnprovedPrivateName);
    if (installations.sites.size() > 1) {
      const auto& other = &installation == &installations.sites.front() ? installations.sites.back() : installations.sites.front();
      const auto wrong = read(&other);
      test::Check(std::get<ClassInitializerError>(std::get<ClassInitializerReadFailure>(wrong)) == ClassInitializerError::kInput);
    }
    auto loaded = read(&installation);
    const auto* body = std::get_if<ClassInitializerFunction>(&loaded);
    test::Check(body && body->function.input.MatchesOwner(body->context));
    const auto& graph = body->function.values.graph;
    auto syntax = std::get<ResolvedSyntax>(ResolveFunctionSyntax(file, header, index,
        body->context, body->function.body, graph, {0}));
    const auto view = syntax.View();
    const auto control = std::get<ControlPlan>(BuildControlPlan(graph));
    const auto evaluation = std::get<EvaluationPlan>(BuildEvaluationPlan(graph));
    const auto built = BuildFunctionTree(graph, control, evaluation, std::move(syntax.syntax), view);
    const auto* verified = std::get_if<ConstructedFunction>(&built);
    test::Check(verified && verified->flow && verified->flow->original);
    std::vector<std::uint16_t> ordinals;
    for (const auto& operation : verified->tree.operations) {
      const auto* expression = std::get_if<ExprId>(&operation.node);
      if (!expression) continue;
      const auto* definition = std::get_if<FieldDefinitionExpr>(&verified->tree.expressions[expression->value].expression);
      if (!definition) continue;
      const auto* key = std::get_if<PrivateFieldId>(&definition->key);
      if (!key) continue;
      test::Check(key->creator == parent.input.Method() && key->creation == body->context.InitializerSite()->private_class);
      ordinals.push_back(key->ordinal);
    }
    test::Check(ordinals.size() == installation.FieldWindow()->fields);
    std::ranges::sort(ordinals);
    test::Check(std::adjacent_find(ordinals.begin(), ordinals.end()) == ordinals.end());
  }
}

void CheckPrivateInitializerTargets() {
  using namespace analysis;
  using Op = abc::Opcode;
  const auto byte = [](Op value) { return static_cast<std::uint8_t>(value); };
  constexpr auto define = static_cast<std::uint16_t>(Op::kCALLRUNTIME_DEFINEPRIVATEPROPERTY_PREF_IMM8_IMM16_IMM16_V8);
  const auto field = [&](std::vector<std::uint8_t>& bytes, std::uint8_t depth, std::uint8_t slot, std::uint8_t receiver) {
    bytes.insert(bytes.end(), {byte(Op::kLDUNDEFINED), static_cast<std::uint8_t>(define),
        static_cast<std::uint8_t>(define >> 8), 0, depth, 0, slot, 0, receiver});
  };
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(2, 1, {.this_slot = true}));
  const PrivateNameWindow names{{1}, 3, 1, {}};
  const auto prove = [&](const auto& bytes, CapturedDepth depth = {}) {
    return ProvePrivateFieldInitialization(test::Body(bytes), abc::ProfileId::kDynamic1301, frame, names, depth);
  };
  const auto branded = [&](const auto& bytes, PrivateNameWindow window = {{1}, 3, 1, LexicalSlot{5}}) {
    return ProvePrivateFieldInitialization(test::Body(bytes), abc::ProfileId::kDynamic1301, frame, window, {});
  };
  std::vector<std::uint8_t> mark;
  field(mark, 0, 5, 2);
  auto mixed = mark;
  field(mixed, 0, 1, 2);
  mixed.push_back(byte(Op::kRETURNUNDEFINED));
  const auto check_mark = [&](const auto& bytes) {
    const auto result = branded(bytes);
    const auto* fields = std::get_if<PrivateFieldInitialization>(&result);
    test::Check(fields && fields->order == std::vector<LexicalSlot>{{1}} &&
        fields->sites.size() == 1 && fields->declarations.size() == 1 &&
        fields->brand_sites.size() == 1 && fields->brand_before_effects);
  };
  check_mark(mixed);
  auto copied = mixed;
  copied.insert(copied.begin() + 1, {byte(Op::kSTA_V8), 0, byte(Op::kLDA_V8), 0});
  check_mark(copied);
  auto observed = mixed;
  observed.insert(observed.begin(), {byte(Op::kLDA_V8), 0, byte(Op::kCALLARG0_IMM8), 0});
  const auto preceding_call = branded(observed);
  test::Check(!std::get<PrivateFieldInitialization>(preceding_call).brand_before_effects);
  auto invalid = mixed;
  invalid.front() = byte(Op::kLDNULL);
  test::Check(std::holds_alternative<PrivateFieldInitializationError>(branded(invalid)));
  invalid = mixed;
  invalid.insert(invalid.begin(), mark.begin(), mark.end());
  test::Check(std::holds_alternative<PrivateFieldInitializationError>(branded(invalid)));
  invalid = mixed;
  invalid.erase(invalid.begin(), invalid.begin() + mark.size());
  test::Check(std::holds_alternative<PrivateFieldInitializationError>(branded(invalid)));
  invalid.insert(invalid.end() - 1, mark.begin(), mark.end());
  test::Check(std::holds_alternative<PrivateFieldInitializationError>(branded(invalid)));
  mark.push_back(byte(Op::kRETURNUNDEFINED));
  const auto only = branded(mark, {{4}, 0, 1, LexicalSlot{5}});
  test::Check(std::get<PrivateFieldInitialization>(only).order.empty());

  std::vector<std::uint8_t> normal{byte(Op::kMOV_V8_V8), 1, 2};
  field(normal, 0, 3, 1);
  field(normal, 0, 1, 2);
  normal.push_back(byte(Op::kRETURNUNDEFINED));
  const auto proven = prove(normal);
  const auto* fields = std::get_if<PrivateFieldInitialization>(&proven);
  test::Check(fields && fields->order == std::vector<LexicalSlot>{{3}, {1}} && fields->sites.size() == 2);
  test::Check(fields->declarations.size() == 2 && fields->declarations[0].ordinal == 2 &&
      fields->declarations[1].ordinal == 0 &&
      std::get<SpecialValue>(fields->declarations[0].value) == SpecialValue::kUndefined);

  std::vector<std::uint8_t> local{byte(Op::kNEWLEXENV_IMM8), 4};
  field(local, 2, 3, 2);
  local.push_back(byte(Op::kPOPLEXENV));
  local.push_back(byte(Op::kRETURNUNDEFINED));
  const auto nested = prove(local, {1});
  const auto* nested_fields = std::get_if<PrivateFieldInitialization>(&nested);
  test::Check(nested_fields && nested_fields->sites.size() == 1 &&
      nested_fields->sites.front().address.depth == LexicalDepth{2} &&
      nested_fields->sites.front().address.slot == LexicalSlot{3});
  test::Check(std::get<PrivateFieldInitializationError>(prove(local)) == PrivateFieldInitializationError::kBinding);

  std::vector<std::uint8_t> split{byte(Op::kLDA_V8), 0, byte(Op::kJEQZ_IMM8), 0};
  field(split, 0, 1, 2);
  const auto jump = split.size();
  split.insert(split.end(), {byte(Op::kJMP_IMM8), 0});
  const auto other = split.size();
  field(split, 0, 1, 2);
  const auto join = split.size();
  split.push_back(byte(Op::kRETURNUNDEFINED));
  split[3] = static_cast<std::uint8_t>(other - 2);
  split[jump + 1] = static_cast<std::uint8_t>(join - jump);
  const auto merged = prove(split);
  const auto* shared = std::get_if<PrivateFieldInitialization>(&merged);
  test::Check(shared && shared->order == std::vector<LexicalSlot>{{1}} && shared->sites.size() == 2);
  test::Check(shared->declarations.size() == 1 && shared->declarations[0].ordinal == 0);
  auto differing_value = split;
  differing_value[other] = byte(Op::kLDNULL);
  const auto differing = prove(differing_value);
  test::Check(std::get<PrivateFieldInitialization>(differing).declarations.empty());
  split[3] = static_cast<std::uint8_t>(join - 2);
  test::Check(std::get<PrivateFieldInitializationError>(prove(split)) == PrivateFieldInitializationError::kOrder);

  std::vector<std::uint8_t> effect{byte(Op::kLDA_V8), 0, byte(Op::kCALLARG0_IMM8), 0};
  field(effect, 0, 1, 2);
  effect.push_back(byte(Op::kRETURNUNDEFINED));
  const auto effect_order = prove(effect);
  test::Check(std::get<PrivateFieldInitialization>(effect_order).declarations.empty());

  std::vector<std::uint8_t> integer;
  field(integer, 0, 1, 2);
  integer[0] = byte(Op::kLDAI_IMM32);
  integer.insert(integer.begin() + 1, {7, 0, 0, 0});
  integer.push_back(byte(Op::kRETURNUNDEFINED));
  const auto literal = prove(integer);
  const auto& declarations = std::get<PrivateFieldInitialization>(literal).declarations;
  test::Check(declarations.size() == 1);
  const auto& declaration = declarations.front();
  test::Check(std::get<analysis::IntegerLiteral>(declaration.value).value == 7);
  std::string fragment = "prefix";
  AppendPrivateFieldFragment(fragment, declarations);
  test::Check(fragment.ends_with("  #field0 = 7;\n"));

  // Preserve the initializer's pool identity through register transport.
  // A slot without file-owned text cannot publish even a partial group.
  for (const bool copy : {false, true}) {
    std::vector<std::uint8_t> input{byte(Op::kLDA_STR_ID16), 7, 1};
    if (copy) input.insert(input.end(), {byte(Op::kSTA_V8), 0, byte(Op::kLDA_V8), 0});
    const auto start = input.size();
    field(input, 0, 1, 2);
    input.erase(input.begin() + start);
    input.push_back(byte(Op::kRETURNUNDEFINED));
    const auto strings = prove(input);
    const auto& items = std::get<PrivateFieldInitialization>(strings).declarations;
    test::Check(items.size() == 1);
    const auto& text = std::get<PrivateFieldString>(items.front().value);
    test::Check(text.value == abc::PoolIndex{0x107} && !text.text);
    std::string incomplete = "prior";
    AppendPrivateFieldFragment(incomplete, items);
    test::Check(incomplete == "prior");
    input.front() = byte(Op::kLDBIGINT_ID16);
    const auto other_literal = prove(input);
    test::Check(std::get<PrivateFieldInitialization>(other_literal).declarations.empty());
  }

  for (const bool defines_on_catch : {true, false}) {
    std::vector<std::uint8_t> protected_field;
    field(protected_field, 0, 1, 2);
    protected_field.push_back(byte(Op::kRETURNUNDEFINED));
    const abc::CodeOffset catch_pc{static_cast<std::uint32_t>(protected_field.size())};
    if (defines_on_catch) field(protected_field, 0, 1, 2);
    protected_field.push_back(byte(Op::kRETURNUNDEFINED));
    auto body = test::Body(protected_field);
    const auto& def = body.instructions[1];
    body.tries.push_back({def.offset, def.decoded.size, 0, 1});
    body.handlers.push_back({{}, catch_pc, static_cast<std::uint32_t>(protected_field.size()) - catch_pc.value});
    const auto result = ProvePrivateFieldInitialization(body, abc::ProfileId::kDynamic1301, frame, names, {});
    if (defines_on_catch) {
      const auto& checked = std::get<PrivateFieldInitialization>(result);
      test::Check(checked.order == std::vector<LexicalSlot>{{1}} && checked.declarations.empty());
    } else {
      test::Check(std::get<PrivateFieldInitializationError>(result) == PrivateFieldInitializationError::kOrder);
    }
  }

  for (const auto [slot, receiver, error] : {
      std::tuple{std::uint8_t{1}, std::uint8_t{0}, PrivateFieldInitializationError::kReceiver},
      std::tuple{std::uint8_t{4}, std::uint8_t{2}, PrivateFieldInitializationError::kBinding},
      std::tuple{std::uint8_t{3}, std::uint8_t{2}, PrivateFieldInitializationError::kOrder}}) {
    std::vector<std::uint8_t> adverse;
    field(adverse, 0, 3, 2);
    field(adverse, 0, slot, receiver);
    adverse.push_back(byte(Op::kRETURNUNDEFINED));
    test::Check(std::get<PrivateFieldInitializationError>(prove(adverse)) == error);
  }
}
enum class Mutation {
  kNone, kOverwrite, kReturn, kEntry, kOuterPop, kDebugger, kTyped, kDoublePop,
  kPrivateCreate, kPrivateClass, kPrivateOverwrite
};
enum class Publication {
  kNone, kAfterPop, kCopiedPhi, kMixedPhi, kBeforeInstall, kDifferentClass,
  kRepeatedClass, kUnrelatedLoop
};
enum class ReceiverUse {
  kNone, kNamed, kComputed, kLateNamed, kValue,
  kPrototypeMethod, kNestedCaptureHome, kRepeatedReadHome, kForeignHome, kPrototypeEscape,
  kMixedPrototypeEscape, kLatePrototypeEscape, kMemberEscape, kLateMemberEscape,
  kNestedMemberEscape, kMemberCall, kMixedMemberEscape, kAccessorResultEscape, kAccessorResultHome,
  kLocalMemberStore, kMemberCreatedInChildFrame, kLocalMemberRead, kMemberStoreToAncestor,
  kReplacedMemberStore, kMemberOverwrittenAfterInstall,
  kPrototypePublishedFirst, kPrototypePublishesReplacedInitializer,
  kConstructorCalledFirst, kConstructorCallsReplacedInitializer,
  kWriteAfterPublication, kWriteToFreshFrameAfterPublication, kWriteBeforeInitializer
};
enum class HomeBase { kPrototype, kConstructor };
static_assert(!std::is_default_constructible_v<EnvironmentCleanup>);
static_assert(!std::is_copy_constructible_v<EnvironmentCleanup>);
abc::MethodBody Body(unsigned count, Mutation mutation = Mutation::kNone,
    Publication publication = Publication::kNone, ReceiverUse use = ReceiverUse::kNone,
    std::optional<abc::Opcode> heritage = {}, HomeBase home = HomeBase::kPrototype) {
  const auto op = [](abc::Opcode code) { return static_cast<std::uint8_t>(code); };
  constexpr unsigned kByteBits = 8;
  constexpr auto kThrow = static_cast<std::uint16_t>(abc::Opcode::kTHROW_PREF_NONE);
  std::vector<std::uint8_t> bytes;
  std::vector<abc::TryRegion> tries;
  std::vector<abc::CatchHandler> handlers;
  const auto define_class = [&] {
    if (heritage) bytes.insert(bytes.end(), {op(*heritage), op(abc::Opcode::kSTA_V8), 0});
    bytes.insert(bytes.end(),{op(abc::Opcode::kDEFINECLASSWITHBUFFER_IMM8_ID16_ID16_IMM16_V8),0,1,0,2,0,0,0,0});
  };
  const auto store_module = [&] { bytes.insert(bytes.end(),{op(abc::Opcode::kSTMODULEVAR_IMM8),0}); };
  const bool member_observed = use == ReceiverUse::kMemberEscape || use == ReceiverUse::kLateMemberEscape ||
      use == ReceiverUse::kNestedMemberEscape || use == ReceiverUse::kMemberCall ||
      use == ReceiverUse::kMixedMemberEscape;
  const bool prototype_published_first = use == ReceiverUse::kPrototypePublishedFirst ||
      use == ReceiverUse::kPrototypePublishesReplacedInitializer;
  const bool constructor_called_first = use == ReceiverUse::kConstructorCalledFirst ||
      use == ReceiverUse::kConstructorCallsReplacedInitializer;
  const bool early_observer = prototype_published_first || constructor_called_first;
  const bool late_write = use == ReceiverUse::kWriteAfterPublication || use == ReceiverUse::kWriteToFreshFrameAfterPublication;
  const bool child_member = use == ReceiverUse::kMemberCreatedInChildFrame;
  const bool lexical_member = early_observer || late_write || use == ReceiverUse::kWriteBeforeInitializer ||
      use == ReceiverUse::kLocalMemberStore || child_member || use == ReceiverUse::kLocalMemberRead ||
      use == ReceiverUse::kMemberStoreToAncestor || use == ReceiverUse::kReplacedMemberStore ||
      use == ReceiverUse::kMemberOverwrittenAfterInstall;
  constexpr std::uint8_t kLocalMemberCell = 0x10, kAncestorMemberCell = 0x11;
  const bool accessor_result = use == ReceiverUse::kAccessorResultEscape || use == ReceiverUse::kAccessorResultHome;
  const auto observe = [&] {
    constexpr std::uint8_t key = 9;
    bytes.insert(bytes.end(),{op(abc::Opcode::kSTA_V8),1});
    if (use == ReceiverUse::kComputed)
      bytes.insert(bytes.end(),{op(abc::Opcode::kLDA_STR_ID16),key,0,op(abc::Opcode::kLDOBJBYVALUE_IMM8_V8),0,1});
    else if (use == ReceiverUse::kValue)
      bytes.insert(bytes.end(),{op(abc::Opcode::kTYPEOF_IMM8),0});
    else if (home == HomeBase::kPrototype)
      bytes.insert(bytes.end(),{op(abc::Opcode::kLDOBJBYNAME_IMM8_ID16),0,key,0});
    if (use == ReceiverUse::kPrototypeMethod || use == ReceiverUse::kNestedCaptureHome ||
        use == ReceiverUse::kRepeatedReadHome ||
        use == ReceiverUse::kForeignHome || member_observed || lexical_member) {
      // Keep a receiver copy across creation. Both variants use the same
      // descriptor write, but only one method captures that receiver.
      bytes.insert(bytes.end(),{op(abc::Opcode::kSTA_V8),2});
      if (use == ReceiverUse::kRepeatedReadHome || use == ReceiverUse::kForeignHome)
        bytes.insert(bytes.end(),{op(abc::Opcode::kLDA_V8),1});
      if (use == ReceiverUse::kRepeatedReadHome)
        bytes.insert(bytes.end(),{op(abc::Opcode::kLDOBJBYNAME_IMM8_ID16),1,key,0});
      if (use == ReceiverUse::kNestedCaptureHome)
        bytes.insert(bytes.end(),{op(abc::Opcode::kNEWLEXENV_IMM8),1,op(abc::Opcode::kLDA_V8),2});
      bytes.insert(bytes.end(),{op(abc::Opcode::kDEFINEMETHOD_IMM8_ID16_IMM8),0,1,0,0,
          op(abc::Opcode::kSTOWNBYNAME_IMM8_ID16_V8),0,10,0,2});
      if (use == ReceiverUse::kNestedCaptureHome)
        bytes.push_back(op(abc::Opcode::kPOPLEXENV));
      if (child_member)
        bytes.insert(bytes.end(),{op(abc::Opcode::kSTA_V8),3,op(abc::Opcode::kNEWLEXENV_IMM8),1,
            op(abc::Opcode::kLDA_V8),3});
      if (use == ReceiverUse::kNestedMemberEscape || lexical_member)
        bytes.insert(bytes.end(),{op(abc::Opcode::kDEFINEMETHOD_IMM8_ID16_IMM8),1,2,0,0});
      if (child_member) bytes.push_back(op(abc::Opcode::kPOPLEXENV));
      if (use == ReceiverUse::kMixedMemberEscape) {
        bytes.insert(bytes.end(),{op(abc::Opcode::kSTA_V8),2,op(abc::Opcode::kLDA_V8),0,
            op(abc::Opcode::kJEQZ_IMM8),6,op(abc::Opcode::kLDA_V8),2,op(abc::Opcode::kJMP_IMM8),4,
            op(abc::Opcode::kLDUNDEFINED),op(abc::Opcode::kNOP)});
      }
      if (lexical_member) {
        const auto cell = use == ReceiverUse::kMemberStoreToAncestor ? kAncestorMemberCell : kLocalMemberCell;
        bytes.insert(bytes.end(),{op(abc::Opcode::kSTLEXVAR_IMM4_IMM4),cell});
        if (use == ReceiverUse::kLocalMemberRead)
          bytes.insert(bytes.end(),{op(abc::Opcode::kLDLEXVAR_IMM4_IMM4),cell,op(abc::Opcode::kSTMODULEVAR_IMM8),1});
        if (use == ReceiverUse::kReplacedMemberStore)
          bytes.insert(bytes.end(),{op(abc::Opcode::kLDUNDEFINED),op(abc::Opcode::kSTLEXVAR_IMM4_IMM4),cell});
      }
      if (use == ReceiverUse::kLateMemberEscape)
        bytes.insert(bytes.end(),{op(abc::Opcode::kSTA_V8),2});
      else if (use == ReceiverUse::kMemberCall)
        bytes.insert(bytes.end(),{op(abc::Opcode::kCALLARG0_IMM8),0});
      else if (member_observed)
        bytes.insert(bytes.end(),{op(abc::Opcode::kSTMODULEVAR_IMM8),1});
    }
    if (accessor_result) {
      bytes.insert(bytes.end(),{op(abc::Opcode::kSTA_V8),2,
          op(abc::Opcode::kDEFINEMETHOD_IMM8_ID16_IMM8),0,1,0,0,op(abc::Opcode::kSTA_V8),0,
          op(abc::Opcode::kLDA_STR_ID16),10,0,op(abc::Opcode::kSTA_V8),3,
          op(abc::Opcode::kLDUNDEFINED),op(abc::Opcode::kSTA_V8),4,op(abc::Opcode::kLDFALSE),
          op(abc::Opcode::kDEFINEGETTERSETTERBYVALUE_V8_V8_V8_V8),2,3,0,4});
      if (use == ReceiverUse::kAccessorResultEscape)
        bytes.insert(bytes.end(),{op(abc::Opcode::kSTMODULEVAR_IMM8),1});
      else
        bytes.insert(bytes.end(),{op(abc::Opcode::kDEFINEMETHOD_IMM8_ID16_IMM8),1,2,0,0,
            op(abc::Opcode::kSTOWNBYNAME_IMM8_ID16_V8),0,11,0,2});
    }
    if (use == ReceiverUse::kMixedPrototypeEscape) {
      bytes.insert(bytes.end(),{op(abc::Opcode::kSTA_V8),2,op(abc::Opcode::kLDA_V8),0,
          op(abc::Opcode::kJEQZ_IMM8),6,op(abc::Opcode::kLDA_V8),2,op(abc::Opcode::kJMP_IMM8),4,
          op(abc::Opcode::kLDUNDEFINED),op(abc::Opcode::kNOP)});
    }
    if (use == ReceiverUse::kPrototypeEscape || use == ReceiverUse::kMixedPrototypeEscape)
      bytes.insert(bytes.end(),{op(abc::Opcode::kSTMODULEVAR_IMM8),1});
    if (use == ReceiverUse::kLatePrototypeEscape)
      bytes.insert(bytes.end(),{op(abc::Opcode::kSTA_V8),2});
    bytes.insert(bytes.end(),{op(abc::Opcode::kLDA_V8),1});
  };
  for (unsigned i = 0; i < count; ++i) {
    if (mutation != Mutation::kOuterPop)
      bytes.insert(bytes.end(),{op(abc::Opcode::kNEWLEXENV_IMM8),static_cast<std::uint8_t>(lexical_member ? 2 : 1)});
    if (use == ReceiverUse::kWriteBeforeInitializer)
      bytes.insert(bytes.end(),{op(abc::Opcode::kLDUNDEFINED),op(abc::Opcode::kSTLEXVAR_IMM4_IMM4),kLocalMemberCell});
    if (mutation == Mutation::kDoublePop) bytes.insert(bytes.end(),{op(abc::Opcode::kNEWLEXENV_IMM8),1});
    const auto class_pc = bytes.size();
    if (mutation == Mutation::kPrivateClass || mutation == Mutation::kPrivateOverwrite) {
      define_class();
      if (mutation == Mutation::kPrivateOverwrite)
        bytes.insert(bytes.end(),{op(abc::Opcode::kSTLEXVAR_IMM4_IMM4),0});
    }
    if (use != ReceiverUse::kNone && use != ReceiverUse::kLateNamed) observe();
    if (publication == Publication::kBeforeInstall) store_module();
    const auto begin = static_cast<std::uint32_t>(bytes.size());
    if (mutation == Mutation::kPrivateCreate || mutation == Mutation::kPrivateClass ||
        mutation == Mutation::kPrivateOverwrite) {
      constexpr auto create = static_cast<std::uint16_t>(abc::Opcode::kCALLRUNTIME_CREATEPRIVATEPROPERTY_PREF_IMM16_ID16);
      bytes.insert(bytes.end(), {static_cast<std::uint8_t>(create), static_cast<std::uint8_t>(create >> kByteBits),
          1, 0, 0, 0});
    } else {
      if (use == ReceiverUse::kLateNamed) observe();
      bytes.insert(bytes.end(),{op(abc::Opcode::kTRYLDGLOBALBYNAME_IMM8_ID16),0,0,0});
    }
    tries.push_back({{begin},static_cast<std::uint32_t>(bytes.size()-begin),i,1});
    if (early_observer) {
      // One arm exposes or invokes the constructor. The other publishes the
      // class with its original initializer still stored.
      bytes.insert(bytes.end(),{op(abc::Opcode::kLDA_V8),0});
      const auto skip = bytes.size();
      bytes.insert(bytes.end(),{op(abc::Opcode::kJEQZ_IMM8),0});
      if (use == ReceiverUse::kPrototypePublishesReplacedInitializer || use == ReceiverUse::kConstructorCallsReplacedInitializer)
        bytes.insert(bytes.end(),{op(abc::Opcode::kLDUNDEFINED),op(abc::Opcode::kSTLEXVAR_IMM4_IMM4),kLocalMemberCell});
      if (prototype_published_first)
        bytes.insert(bytes.end(),{op(abc::Opcode::kLDA_V8),2,op(abc::Opcode::kSTMODULEVAR_IMM8),1});
      else
        bytes.insert(bytes.end(),{op(abc::Opcode::kNEWOBJRANGE_IMM8_IMM8_V8),0,1,1});
      bytes.insert(bytes.end(),{op(abc::Opcode::kPOPLEXENV),op(abc::Opcode::kRETURNUNDEFINED)});
      bytes[skip+1] = static_cast<std::uint8_t>(bytes.size()-skip);
      bytes.insert(bytes.end(),{op(abc::Opcode::kLDA_V8),1});
    }
    if (use == ReceiverUse::kMemberOverwrittenAfterInstall)
      bytes.insert(bytes.end(),{op(abc::Opcode::kLDUNDEFINED),op(abc::Opcode::kSTLEXVAR_IMM4_IMM4),kLocalMemberCell,
          op(abc::Opcode::kLDA_V8),1});
    if (use == ReceiverUse::kLatePrototypeEscape || use == ReceiverUse::kLateMemberEscape)
      bytes.insert(bytes.end(),{op(abc::Opcode::kLDA_V8),2,op(abc::Opcode::kSTMODULEVAR_IMM8),1,
          op(abc::Opcode::kLDA_V8),1});
    if (late_write) {
      store_module();
      if (use == ReceiverUse::kWriteToFreshFrameAfterPublication)
        bytes.insert(bytes.end(),{op(abc::Opcode::kPOPLEXENV),op(abc::Opcode::kNEWLEXENV_IMM8),2});
      bytes.insert(bytes.end(),{op(abc::Opcode::kLDUNDEFINED),op(abc::Opcode::kSTLEXVAR_IMM4_IMM4),kLocalMemberCell,
          op(abc::Opcode::kPOPLEXENV)});
      continue;
    }
    if (mutation == Mutation::kEntry) {
      test::Check(count == 1);
      constexpr std::uint8_t kJumpSize = 2;
      bytes.insert(bytes.end(),{op(abc::Opcode::kJMP_IMM8),kJumpSize});
    } else {
      if (publication == Publication::kDifferentClass) define_class();
      if (publication == Publication::kRepeatedClass) {
        const auto displacement = static_cast<std::uint8_t>(class_pc - bytes.size());
        bytes.insert(bytes.end(),{op(abc::Opcode::kJEQZ_IMM8),displacement});
      }
      bytes.push_back(op(abc::Opcode::kPOPLEXENV));
      if (mutation == Mutation::kDoublePop) bytes.push_back(op(abc::Opcode::kPOPLEXENV));
      if (publication == Publication::kCopiedPhi || publication == Publication::kMixedPhi) {
        // Both arms reload the same value in the positive fixture. The
        // negative uses a different value on just one incoming Phi edge.
        bytes.insert(bytes.end(),{op(abc::Opcode::kSTA_V8),1,
            op(abc::Opcode::kJEQZ_IMM8),6,op(abc::Opcode::kLDA_V8),1,op(abc::Opcode::kJMP_IMM8),4});
        if (publication == Publication::kCopiedPhi)
          bytes.insert(bytes.end(),{op(abc::Opcode::kLDA_V8),1});
        else
          bytes.insert(bytes.end(),{op(abc::Opcode::kLDUNDEFINED),op(abc::Opcode::kNOP)});
      }
      if (publication != Publication::kNone && publication != Publication::kBeforeInstall) store_module();
      if (publication == Publication::kUnrelatedLoop)
        bytes.insert(bytes.end(),{op(abc::Opcode::kJEQZ_IMM8),0});
    }
  }
  if (mutation != Mutation::kEntry) bytes.push_back(op(abc::Opcode::kRETURNUNDEFINED));
  for (unsigned i = 0; i < count; ++i) {
    const auto begin = static_cast<std::uint32_t>(bytes.size());
    if (mutation == Mutation::kOverwrite) bytes.push_back(op(abc::Opcode::kLDUNDEFINED));
    if (mutation == Mutation::kDebugger) bytes.push_back(op(abc::Opcode::kDEBUGGER));
    bytes.push_back(op(abc::Opcode::kPOPLEXENV));
    if (mutation == Mutation::kDoublePop) bytes.push_back(op(abc::Opcode::kPOPLEXENV));
    if (mutation == Mutation::kReturn) bytes.push_back(op(abc::Opcode::kRETURNUNDEFINED));
    else bytes.insert(bytes.end(),{static_cast<std::uint8_t>(kThrow),static_cast<std::uint8_t>(kThrow >> kByteBits)});
    handlers.push_back({mutation == Mutation::kTyped ? std::optional{abc::CatchTypeIndex{0}} : std::nullopt,
        {begin},static_cast<std::uint32_t>(bytes.size()-begin)});
  }
  auto body = test::Body(bytes); body.tries = std::move(tries); body.handlers = std::move(handlers); return body;
}

void CheckComputedPrivateWindow() {
  using Op = abc::Opcode;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  constexpr auto convert = static_cast<std::uint16_t>(Op::kCALLRUNTIME_TOPROPERTYKEY_PREF_NONE);
  constexpr auto install = static_cast<std::uint16_t>(Op::kCALLRUNTIME_CREATEPRIVATEPROPERTY_PREF_IMM16_ID16);
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(1,0,{}));
  enum class Change { kNone, kMarker, kOverwrite, kSkipStore };
  for (const auto change : {Change::kNone, Change::kMarker, Change::kOverwrite, Change::kSkipStore}) {
    std::vector<std::uint8_t> bytes{
        byte(Op::kNEWLEXENV_IMM8), 1, byte(change == Change::kMarker ? Op::kLDHOLE : Op::kLDTRUE),
        byte(Op::kSTLEXVAR_IMM4_IMM4), 0, byte(Op::kNEWLEXENV_IMM8), 2,
        byte(Op::kLDLEXVAR_IMM4_IMM4), 1, static_cast<std::uint8_t>(convert),
        static_cast<std::uint8_t>(convert >> 8)};
    if (change == Change::kSkipStore) bytes.insert(bytes.end(), {byte(Op::kJEQZ_IMM8), 4});
    bytes.insert(bytes.end(), {byte(Op::kSTLEXVAR_IMM4_IMM4), 0});
    if (change == Change::kOverwrite)
      bytes.insert(bytes.end(), {byte(Op::kLDHOLE), byte(Op::kSTLEXVAR_IMM4_IMM4), 0});
    bytes.insert(bytes.end(), {byte(Op::kDEFINECLASSWITHBUFFER_IMM8_ID16_ID16_IMM16_V8), 0, 1, 0, 2, 0, 0, 0, 0});
    const abc::CodeOffset pc{static_cast<std::uint32_t>(bytes.size())};
    bytes.insert(bytes.end(), {static_cast<std::uint8_t>(install), static_cast<std::uint8_t>(install >> 8),
        1, 0, 0, 0, byte(Op::kPOPLEXENV), byte(Op::kPOPLEXENV), byte(Op::kRETURNUNDEFINED)});
    const auto proof = std::get<EnvironmentCleanup>(
        EnvironmentCleanup::Build(test::Body(bytes), abc::ProfileId::kDynamic1206, frame));
    const auto* site = proof.PrivateNamesAt(pc);
    test::Check(site != nullptr);
    const auto window = analysis::ProvePrivateNameWindow(site->creation, {}, site->allocation, site->direct_domains);
    if (change == Change::kNone)
      test::Check(std::get<analysis::PrivateNameWindow>(window).first.value == 1);
    else
      test::Check(std::get<analysis::PrivateNameWindowError>(window) ==
          analysis::PrivateNameWindowError::kUnprovedFirstHole);
  }
}

void CheckPrivateEntryLifetime() {
  using Op = abc::Opcode;
  using analysis::PrivateNameWindow;
  const auto byte = [](Op op) { return static_cast<std::uint8_t>(op); };
  enum class Access {
    kBefore, kAfter, kWrite, kNested, kAncestor, kFresh, kReinstall, kReinstallFresh, kDisjoint, kJoin
  };
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(1,0,{}));
  const auto create = static_cast<std::uint16_t>(Op::kCALLRUNTIME_CREATEPRIVATEPROPERTY_PREF_IMM16_ID16);
  for (const auto access : {Access::kBefore, Access::kAfter, Access::kWrite, Access::kNested, Access::kAncestor,
      Access::kFresh, Access::kReinstall, Access::kReinstallFresh, Access::kDisjoint, Access::kJoin}) {
    std::vector<std::uint8_t> bytes{byte(Op::kNEWLEXENV_IMM8), 1,
        byte(Op::kDEFINECLASSWITHBUFFER_IMM8_ID16_ID16_IMM16_V8), 0, 1, 0, 2, 0, 0, 0, 0};
    const auto install = [&] {
      const abc::CodeOffset pc{static_cast<std::uint32_t>(bytes.size())};
      bytes.insert(bytes.end(), {static_cast<std::uint8_t>(create), static_cast<std::uint8_t>(create >> 8), 1, 0, 0, 0});
      return pc;
    };
    const auto load = [&](std::uint8_t depth) { bytes.insert(bytes.end(), {byte(Op::kLDLEXVAR_IMM4_IMM4), depth}); };
    const auto branch = [&](Op opcode) {
      const auto pc = bytes.size();
      bytes.insert(bytes.end(), {byte(opcode), 0});
      return pc;
    };
    const auto patch = [&](std::size_t from) { bytes[from + 1] = static_cast<std::uint8_t>(bytes.size() - from); };
    const bool conditional = access == Access::kDisjoint || access == Access::kJoin;
    const auto split = conditional ? branch(Op::kJEQZ_IMM8) : 0;
    if (access == Access::kBefore) load(0);
    const auto first = install();
    const auto width = static_cast<std::uint32_t>(bytes.size()) - first.value;
    switch (access) {
      case Access::kBefore: break;
      case Access::kAfter: load(0); break;
      case Access::kWrite: bytes.insert(bytes.end(), {byte(Op::kLDUNDEFINED), byte(Op::kSTLEXVAR_IMM4_IMM4), 0}); break;
      case Access::kNested:
      case Access::kAncestor:
        bytes.insert(bytes.end(), {byte(Op::kNEWLEXENV_IMM8), 1});
        load(access == Access::kAncestor ? 1 : 0);
        bytes.push_back(byte(Op::kPOPLEXENV));
        break;
      case Access::kFresh:
      case Access::kReinstallFresh:
        bytes.insert(bytes.end(), {byte(Op::kPOPLEXENV), byte(Op::kNEWLEXENV_IMM8), 1});
        if (access == Access::kReinstallFresh) install(); else load(0);
        break;
      case Access::kReinstall: install(); break;
      case Access::kDisjoint: {
        const auto skip = branch(Op::kJMP_IMM8);
        patch(split);
        load(0);
        patch(skip);
        break;
      }
      case Access::kJoin: patch(split); load(0); break;
    }
    bytes.insert(bytes.end(), {byte(Op::kPOPLEXENV), byte(Op::kRETURNUNDEFINED)});
    const abc::CodeOffset handler{static_cast<std::uint32_t>(bytes.size())};
    constexpr auto rethrow = static_cast<std::uint16_t>(Op::kTHROW_PREF_NONE);
    bytes.insert(bytes.end(), {byte(Op::kPOPLEXENV), static_cast<std::uint8_t>(rethrow), static_cast<std::uint8_t>(rethrow >> 8)});
    auto body = test::Body(bytes);
    body.tries.push_back({first,width,0,1});
    body.handlers.push_back({{},handler,static_cast<std::uint32_t>(bytes.size()) - handler.value});
    const auto proof = std::get<EnvironmentCleanup>(EnvironmentCleanup::Build(body,abc::ProfileId::kDynamic1301,frame));
    const auto* site = proof.PrivateNamesAt(first);
    test::Check(site != nullptr);
    const bool expected = access == Access::kBefore || access == Access::kNested || access == Access::kFresh ||
        access == Access::kReinstallFresh || access == Access::kDisjoint;
    test::Check(proof.EntryPreserves(*site,PrivateNameWindow{{0},1,0,{}}) == expected);
  }
}
}
int main(int argc, char** argv) {
  if (argc == 1) {
    CheckPrivateInitializerTargets();
    CheckPrivateEntryLifetime();
    CheckComputedPrivateWindow();
  }
  if (argc == 3 || argc == 4) {
    auto file = std::get<std::unique_ptr<corpus::AbcFile>>(corpus::AbcFile::Open(argv[1]));
    const auto fingerprint = std::get<corpus::FileFingerprint>(file->Fingerprint());
    const auto header = std::get<abc::Header>(abc::ParseHeader(std::span(fingerprint.prefix).first(fingerprint.prefix_size),fingerprint.size));
    test::Check(header.checksum == fingerprint.adler32);
    const auto index = std::get<abc::MetadataIndex>(abc::BuildMetadataIndex(*file,header));
    const auto id = std::stoul(argv[2]); test::Check(id <= std::numeric_limits<std::uint32_t>::max());
    const auto method = std::find_if(index.methods.begin(),index.methods.end(),[&](const auto& item) { return item.offset.value == id; });
    test::Check(method != index.methods.end() && method->code);
    const auto call = std::get<abc::CallType>(abc::ReadCallType(*file,header,index,method->annotations));
    const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(method->code->registers,method->code->arguments,abc::DecodeCallFlags(call.value)));
    auto body = std::get<abc::MethodBody>(abc::DecodeMethodBody(*file,header.profile,*method->code));
    if (argc == 4 && std::string_view(argv[3]) == "capture-summary") {
      const auto lookup = std::get<abc::MethodLookup>(abc::MethodLookup::Build(index.methods));
      const MethodConstants constants(*file, header, index, method->offset, {});
      const auto result = ProveCapturePreservation(body, constants, &lookup);
      const auto& summary = std::get<CapturePreservations>(result);
      for (const auto& site : summary.sites) {
        std::cout << site.pc.value;
        for (const auto& write : site.writes)
          std::cout << ' ' << write.depth.value << ',' << write.slot.value;
        std::cout << '\n';
      }
      return 0;
    }
    if (argc == 4 && std::string_view(argv[3]) == "private-captures") {
      const auto lookup = std::get<abc::MethodLookup>(abc::MethodLookup::Build(index.methods));
      const MethodConstants constants(*file, header, index, method->offset, {});
      const CleanupCaptureContext captures{constants, lookup};
      const auto proof = EnvironmentCleanup::Build(body, header.profile, frame, &captures);
      const auto& cleanup = std::get<EnvironmentCleanup>(proof);
      for (const auto& instruction : body.instructions) {
        const auto* site = cleanup.PrivateNamesAt(instruction.offset);
        if (!site) continue;
        std::cout << site->installation.value;
        for (std::uint16_t slot = 0; slot < site->allocation.slots; ++slot)
          if (cleanup.CapturesPreserve(*site, analysis::PrivateNameWindow{{slot}, 1, 0, {}}))
            std::cout << ' ' << slot;
        std::cout << '\n';
      }
      return 0;
    }
    if (argc == 4 && (std::string_view(argv[3]) == "private-field-class" ||
                      std::string_view(argv[3]) == "private-field-members")) {
      const bool members = std::string_view(argv[3]) == "private-field-members";
      const auto record = std::ranges::find(index.records, method->owner_offset, &abc::RecordInfo::offset);
      test::Check(record != index.records.end());
      const auto module = std::get<RecordModuleContext>(ReadRecordModuleContext(
          *file, header, index, *record, abc::FilePackaging::kMerged));
      const auto lookup = std::get<abc::MethodLookup>(abc::MethodLookup::Build(index.methods));
      const auto roles = std::get<analysis::MethodRoleIndex>(analysis::MethodRoleIndex::Build(*file, header, index, lookup));
      const auto functions = std::get<analysis::FunctionCreationSites>(
          analysis::FunctionCreationSites::Build(*file, header, index, lookup));
      const auto classes = std::get<analysis::ClassMethodSites>(
          analysis::ClassMethodSites::Build(*file, header, index, lookup));
      const auto identity = MakeRouteInputIdentity(fingerprint, header);
      const auto entry = std::get<FileFunction>(ReadFunctionValues(*file, header, index,
          *lookup.Find(method->offset), identity, InputCaptureMode::kConditional, &module, nullptr,
          nullptr, FunctionBodyMode::kPrivateClassEntry, nullptr, &lookup));
      const auto private_classes = std::get<std::shared_ptr<const ClassPrivateInstallations>>(
          ReadClassPrivateInstallations(*file, header, index, lookup, entry));
      test::Check(private_classes && !private_classes->sites.empty());
      const GlobalScope globals{};
      for (const auto& proof : private_classes->sites) {
        const auto describe = [](const ClassTreeFailure& failure) {
          std::cerr << "private class preparation variant " << failure.index() << '\n';
          if (const auto* family = std::get_if<FamilyPrepareFailure>(&failure)) {
            const auto detail = FamilyRouteFailure(*family);
            if (detail.method) std::cerr << "method " << detail.method->value << '\n';
            if (detail.pc) std::cerr << "PC " << detail.pc->value << '\n';
            for (const auto& cause : detail.causes.View())
              std::cerr << cause.domain << ' ' << cause.value << '\n';
          }
        };
        std::optional<ClassPreparation> plan;
        if (members || proof.Templates()) {
          const auto prepare = [&](const ClassPrivateInstallation* premise) {
            return PrepareClassTree(*file, header, index, lookup, roles, functions, classes,
                entry, proof.Creation(), identity, &globals, nullptr, {}, {1}, RecoveryMode::kCompleteOnly,
                nullptr, ClassRootBinding::kBind, nullptr, {}, FamilyClassMode::kReject, premise);
          };
          const auto refused = prepare(nullptr);
          const auto& error = std::get<FamilyPrepareFailure>(std::get<ClassTreeFailure>(refused));
          const auto& file_error = std::get<FamilyFileFailure>(error.cause);
          const auto& body_error = std::get<FunctionFileFailure>(file_error.cause);
          const auto& input_error = std::get<FunctionInputFailure>(body_error);
          test::Check(std::get<analysis::SemanticFailure>(input_error.cause).kind ==
              analysis::SemanticError::kUnprovedPrivateName);
          auto input = prepare(&proof);
          if (const auto* failure = std::get_if<ClassTreeFailure>(&input)) describe(*failure);
          test::Check(std::holds_alternative<ClassPreparation>(input));
          plan.emplace(std::get<ClassPreparation>(std::move(input)));
          for (const auto& body : plan->MemberBodies()) {
            const auto& family = std::get<FamilyPreparation>(body);
            if (family.RootCapture())
              std::cerr << "member " << family.Context().Target().value << " requires the creator's lexical bindings\n";
          }
        }
        auto prepared = BuildClassTree(*file, header, index, lookup, roles, functions, classes,
            entry, proof.Creation(), identity, &globals, nullptr, {}, RecoveryMode::kCompleteOnly,
            {1}, nullptr, plan ? &*plan : nullptr, nullptr, nullptr, &proof);
        if (const auto* failure = std::get_if<ClassTreeFailure>(&prepared)) describe(*failure);
        auto* klass = std::get_if<ClassTree>(&prepared);
        test::Check(klass && klass->instance_fields);
        if (members) {
          const auto check = [&](const PreparedFamily& prepared, std::string_view name) {
            const auto& family = prepared.Family();
            const auto& root = family.members[family.root.value];
            test::Check(root.flow.original && root.tree.recovery_issues.empty());
            std::array<unsigned, 3> counts{};
            for (const auto& expression : root.tree.expressions) {
              const auto* field = std::get_if<PrivateFieldExpr>(&expression.expression);
              if (!field) continue;
              const auto& creation = klass->creation;
              test::Check(field->field.creator == creation.creator &&
                  field->field.creation == creation.original_pc.value_or(creation.pc) &&
                  field->field.ordinal < proof.FieldWindow()->fields);
              switch (field->action) {
                case analysis::PrivateFieldAction::kRead: ++counts[0]; break;
                case analysis::PrivateFieldAction::kWrite: ++counts[1]; break;
                case analysis::PrivateFieldAction::kHas: ++counts[2]; break;
                case analysis::PrivateFieldAction::kDefine: test::Check(false); break;
              }
            }
            std::cout << name << (root.flow.original->phases.empty() ? " normal" : " phased");
            for (const auto count : counts) std::cout << ' ' << count;
            std::cout << '\n';
          };
          check(*klass->constructor, "constructor");
          for (const auto& member : klass->members) {
            test::Check(member.has_value());
            const auto name = member->Name();
            check(*member, std::string(name.begin(), name.end()));
          }
          continue;
        }
        const auto& fields = *klass->instance_fields;
        std::ostringstream detached;
        test::Check(std::holds_alternative<TreePrintFailure>(PrintStaticFields(fields.Tree(), detached, 0, &globals, record->offset, fields.Flow().original.get(), true)));
        const auto original_pc = klass->creation.original_pc;
        klass->creation.original_pc = abc::CodeOffset{UINT32_MAX};
        std::ostringstream mismatched;
        test::Check(std::holds_alternative<TreePrintFailure>(PrintClassTree(*klass, mismatched, &globals)));
        klass->creation.original_pc = original_pc;
        std::ostringstream native;
        const auto printed = PrintClassTree(*klass, native, &globals);
        if (const auto* failure = std::get_if<TreePrintFailure>(&printed)) {
          std::cerr << "private class print " << static_cast<unsigned>(failure->kind)
                    << " at site " << static_cast<unsigned>(failure->site);
          if (const auto* cause = std::get_if<TreeStructureError>(&failure->cause))
            std::cerr << ", structure " << static_cast<unsigned>(*cause);
          if (failure->location.pc) std::cerr << ", PC " << failure->location.pc->value;
          std::cerr << '\n' << native.str() << '\n';
        }
        test::Check(std::holds_alternative<PrintedClassTree>(printed));
        test::Check(!std::get<PrintedClassTree>(printed).incomplete);
        if (const auto* table = proof.Templates()) {
          test::Check(klass->members.size() == klass->member_sites.size() + table->methods.size());
          klass->members.pop_back();
          std::ostringstream missing;
          test::Check(std::holds_alternative<TreePrintFailure>(PrintClassTree(*klass, missing, &globals)));
          std::cout << native.str() << '\n';
          continue;
        }
        auto& single = std::get<ClassFieldBody::Body>(klass->instance_fields->source);
        analysis::PrivateFieldId* first = nullptr;
        for (auto& expression : single.tree.expressions) {
          auto* definition = std::get_if<FieldDefinitionExpr>(&expression.expression);
          auto* name = definition ? std::get_if<analysis::PrivateFieldId>(&definition->key) : nullptr;
          if (!name) continue;
          if (!first) {
            first = name;
            continue;
          }
          name->ordinal = first->ordinal;
          std::ostringstream duplicate;
          test::Check(std::holds_alternative<TreePrintFailure>(PrintClassTree(*klass, duplicate, &globals)));
          break;
        }
        std::cout << native.str() << '\n';
      }
      return 0;
    }
    if (argc == 4 && (std::string_view(argv[3]) == "private-installation-values" ||
                     std::string_view(argv[3]) == "private-entry-refusal")) {
      const auto record = std::ranges::find(index.records, method->owner_offset, &abc::RecordInfo::offset);
      test::Check(record != index.records.end());
      const auto context = std::get<RecordModuleContext>(ReadRecordModuleContext(
          *file, header, index, *record, abc::FilePackaging::kMerged));
      const auto lookup = std::get<abc::MethodLookup>(abc::MethodLookup::Build(index.methods));
      const auto position = lookup.Find(method->offset);
      test::Check(position.has_value());
      const auto identity = MakeRouteInputIdentity(fingerprint, header);
      const auto full = ReadFunctionValues(*file, header, index, *position, identity,
          InputCaptureMode::kConditional, &context, nullptr, nullptr, FunctionBodyMode::kPrivateClassEntry, nullptr, &lookup);
      if (std::string_view(argv[3]) == "private-entry-refusal") {
        const auto& refused = std::get<FunctionFileFailure>(full);
        const auto& failure = std::get<FunctionInputFailure>(refused);
        const auto& semantic = std::get<analysis::SemanticFailure>(failure.cause);
        test::Check(semantic.kind == analysis::SemanticError::kUnprovedPrivateName);
        return 0;
      }
      if (const auto* refused = std::get_if<FunctionFileFailure>(&full)) {
        if (const auto* failure = std::get_if<FunctionValueFailure>(refused))
          std::cerr << "private entry value preparation: " << static_cast<unsigned>(failure->cause.reason) << '\n';
        if (const auto* failure = std::get_if<FunctionInputFailure>(refused))
          if (const auto* semantic = std::get_if<analysis::SemanticFailure>(&failure->cause))
            std::cerr << "private entry input at " << semantic->pc.value << ": " << static_cast<unsigned>(semantic->kind) << '\n';
      }
      const auto* entry = std::get_if<FileFunction>(&full);
      test::Check(entry && entry->cleanup && !entry->record_prefix_gap &&
          entry->body.instructions.size() == body.instructions.size() &&
          entry->cleanup->Original().handlers.size() == body.handlers.size());
      auto prepared = ReadFunctionValues(*file, header, index, *position, identity,
          InputCaptureMode::kConditional, &context, nullptr, nullptr, FunctionBodyMode::kCleanupEntry, nullptr, &lookup);
      const auto& result = std::get<FileFunction>(prepared);
      const auto* gap = result.record_prefix_gap.get();
      test::Check(gap && gap->private_installation && gap->class_signature && result.cleanup);
      const auto& installation = *gap->private_installation;
      const auto& cleanup = entry->cleanup->Proof();
      const auto* site = cleanup.PrivateNamesAt(installation.pc);
      test::Check(site && !site->module_stores.empty() && cleanup.Dispatch().Find(installation.pc));
      const auto& input = entry->input.Input();
      const auto& graph = entry->values.graph;
      const auto& initializers = entry->values.initializers;
      const auto& definitions = entry->values.definitions;
      const auto installations = std::ranges::count_if(graph.ops, [](const auto& op) {
        return op.life == analysis::ValueLife::kLive &&
            std::holds_alternative<analysis::CreatePrivateNames>(op.operation);
      });
      test::Check(static_cast<std::size_t>(installations) == cleanup.PrivateNames().size());
      const auto operation = [&](abc::CodeOffset pc) {
        const auto instruction = std::ranges::lower_bound(input.instructions, pc, {}, &analysis::SemanticInstruction::pc);
        test::Check(instruction != input.instructions.end() && instruction->pc == pc);
        return *graph.input.sites[static_cast<std::size_t>(instruction - input.instructions.begin())];
      };
      const auto installed = operation(installation.pc);
      const auto klass = operation(site->class_site);
      test::Check(site->retained_member.has_value());
      const auto save = operation(site->retained_member->store);
      const auto project = [&](std::span<const ClassPrivateInstallation> installations) {
        return ProjectClassMembers(graph, initializers.calls, definitions.sites,
            nullptr, {}, nullptr, ClassStorageSource::kExplicit, &initializers, installations);
      };
      const auto without = std::get<ClassProjection>(project({}));
      test::Check(!without.owners[installed.value]);
      const ClassPrivateInstallationInput request{klass, save, installed, *entry->cleanup,
          *gap->class_signature, installation, header.profile, frame};
      const auto fact = std::get<ClassPrivateInstallation>(ClassPrivateInstallation::Bind(graph, request));
      const auto with = std::get<ClassProjection>(project({&fact, 1}));
      test::Check(with.owners[installed.value] == klass && with.owners[save.value] == klass);
      test::Check(with.key_evaluations == without.key_evaluations && with.owners.size() == without.owners.size());
      for (std::size_t i = 0; i < with.owners.size(); ++i)
        if (i != installed.value) test::Check(with.owners[i] == without.owners[i]);
      for (const auto pc : site->module_stores) {
        test::Check(!with.owners[operation(pc).value]);
      }
      const std::array duplicate{fact, fact};
      test::Check(std::get<ClassInitializerError>(project(duplicate)) == ClassInitializerError::kFlow);
      auto wrong_store = request;
      wrong_store.initializer_store = klass;
      test::Check(std::get<ClassInitializerError>(ClassPrivateInstallation::Bind(graph, wrong_store)) ==
          ClassInitializerError::kInput);
      auto wrong_event = request;
      wrong_event.installation = save;
      test::Check(std::get<ClassInitializerError>(ClassPrivateInstallation::Bind(graph, wrong_event)) ==
          ClassInitializerError::kInput);
      const auto private_classes = std::get<std::shared_ptr<const ClassPrivateInstallations>>(
          ReadClassPrivateInstallations(*file, header, index, lookup, *entry));
      test::Check(private_classes && private_classes->sites.size() == cleanup.PrivateNames().size());
      auto constants = std::get<TreeConstants>(ResolveTreeConstants(*file, header, index, method->offset, graph));
      const auto aliases = std::get<ModuleAliases>(BindModuleAliases(
          *file, header, index, entry->input, entry->values, context, {0}));
      auto evaluated = BuildEvaluationPlan(graph, IncomingCells::kReject, {}, aliases.evaluations, {},
          initializers.calls, analysis::ClosureWrites::kLanguage, definitions.sites, {}, {}, nullptr, {},
          {identity.contract, constants.View(), constants.names}, nullptr, {}, {}, {},
          EvaluationPlan::CellCoverage::kAccesses, ReceiverUses::kMemberReference,
          {&initializers, private_classes});
      if (const auto* error = std::get_if<EvaluationFailure>(&evaluated))
        std::cerr << "private entry evaluation: " << static_cast<unsigned>(error->kind)
                  << ", pc " << error->evaluation.location.pc.value_or(abc::CodeOffset{}).value << '\n';
      auto* evaluation = std::get_if<EvaluationPlan>(&evaluated);
      test::Check(evaluation && evaluation->private_installations == private_classes &&
          std::holds_alternative<std::uint64_t>(VerifyEvaluationPlan(graph, *evaluation)));
      for (const auto& private_class : private_classes->sites) {
        const auto op = private_class.Installation();
        test::Check(evaluation->operations[op.value].kind == EvaluationKind::kMemberProjection &&
            evaluation->class_projection.owners[op.value] == private_class.Creation());
      }
      auto other_graph = graph;
      test::Check(!private_classes->sites.front().Matches(other_graph));
      evaluation->private_installations.reset();
      test::Check(std::holds_alternative<EvaluationFailure>(VerifyEvaluationPlan(graph, *evaluation)));
      CheckPrivateInitializerTree(*file, header, index, lookup, *entry, *private_classes);
      std::cout << "installation PC " << installation.pc.value << " after class PC " << site->class_site.value
                << " before " << site->module_stores.size() << " verified module stores; "
                << installations << " private installations in the full entry\n";
      return 0;
    }
    const auto proof = EnvironmentCleanup::Build(body,header.profile,frame);
    test::Check(std::holds_alternative<EnvironmentCleanup>(proof));
    const auto& cleanup = std::get<EnvironmentCleanup>(proof);
    test::Check(cleanup.Handlers().size() == body.handlers.size());
    if (argc == 4 && std::string_view(argv[3]) == "private-publication") {
      for (const auto& instruction : body.instructions) {
        const auto* site = cleanup.PrivateNamesAt(instruction.offset);
        if (!site) continue;
        for (const auto observer : site->module_stores)
          std::cout << site->installation.value << ' ' << site->class_site.value << ' ' << observer.value << '\n';
      }
      return 0;
    }
    if (argc == 4 && std::string_view(argv[3]) == "private-retained-member") {
      for (const auto& instruction : body.instructions) {
        const auto* site = cleanup.PrivateNamesAt(instruction.offset);
        if (!site || !site->retained_member) continue;
        const auto& member = *site->retained_member;
        const auto target = std::get<abc::PoolReference>(abc::ResolvePoolReference(*file,header,index,
            method->offset,member.method,abc::PoolEntityKind::kMethod));
        std::cout << site->installation.value << ' ' << site->class_site.value << ' '
                  << member.creation.value << ' ' << member.store.value << ' '
                  << member.slot.value << ' ' << member.class_depth.value << ' ' << target.offset.value << '\n';
      }
      return 0;
    }
    if (argc == 4 && std::string_view(argv[3]) == "private-direct-uses") {
      for (const auto& instruction : body.instructions) {
        const auto* site = cleanup.PrivateNamesAt(instruction.offset);
        if (!site) continue;
        for (const auto& use : cleanup.PrivateClassUsesAt(site->class_site)) {
          std::cout << site->installation.value << ' ' << site->class_site.value << ' ';
          if (use.observer) std::cout << use.observer->value;
          else std::cout << '?';
          std::cout << ' ';
          if (use.prototype_key) std::cout << use.prototype_key->value;
          else std::cout << '?';
          std::cout << ' ' << use.prototype_receivers_closed << '\n';
        }
      }
      return 0;
    }
    for (const auto& pop : cleanup.Pops())
      std::cout << "pop PC " << body.instructions[pop.instruction.value].offset.value
                << " allocation PC " << body.instructions[pop.allocation.value].offset.value << '\n';
    for (const auto& handler : cleanup.Handlers())
      std::cout << "handler " << handler.handler.value << " rethrow PC " << body.instructions[handler.rethrow.value].offset.value << '\n';
    const auto instructions = body.instructions.data();
    const auto projection = std::get<CleanupBody>(CleanupBody::Project(body,header.profile,frame));
    const auto& projected = body;
    test::Check(body.instructions.data() == instructions && projected.handlers.empty());
    test::Check(projection.Original().handlers.size() == cleanup.Handlers().size());
    for (const auto& pop : cleanup.Pops()) test::Check(projection.Kind(pop.instruction) == CleanupInstructionKind::kPop);
    RouteInputIdentity identity; identity.profile = header.profile; identity.abc_version = header.version; identity.file_size = header.file_size;
    auto input = FunctionInput::Build(identity,method->offset,method->owner_offset,projected,frame,InputCaptureMode::kConditional);
    test::Check(std::holds_alternative<FunctionInput>(input));
    auto values = BuildFunctionValues(std::get<FunctionInput>(input),projected,frame);
    test::Check(std::holds_alternative<FunctionValues>(values));
    std::cout << "normal-path input and values accepted; no source publication\n";
    const auto& working = std::get<FunctionValues>(values);
    test::Check(working.environments && working.cells);
    const auto self = std::get<ClassSelfStores>(FindClassSelfStores(working.graph,*working.environments,*working.cells,working.initializers.calls));
    test::Check(self.stores.size() == 1);
    for (const auto& binding : self.stores)
      std::cout << "class self: creation PC " << working.graph.origins[working.graph.ops[binding.creation.value].origin.value].pc.value
          << " store PC " << working.graph.origins[working.graph.ops[binding.store.value].origin.value].pc.value
          << " initializer PC " << working.graph.origins[working.graph.ops[binding.initializer.value].origin.value].pc.value << '\n';
    const auto lookup = std::get<abc::MethodLookup>(abc::MethodLookup::Build(index.methods));
    const auto roles = std::get<analysis::MethodRoleIndex>(analysis::MethodRoleIndex::Build(*file,header,index,lookup));
    const auto sites = std::get<analysis::FunctionCreationSites>(analysis::FunctionCreationSites::Build(*file,header,index,lookup));
    FileFunction parent{projected,frame,std::get<FunctionInput>(std::move(input)),std::get<FunctionValues>(std::move(values))};
    test::Check(parent.values.initializers.calls.size() == 1);
    auto loaded = ReadClassInitializerFunction(*file,header,index,lookup,roles,sites,parent,parent.values.initializers.calls[0]);
    test::Check(std::holds_alternative<ClassInitializerFunction>(loaded));
    const auto& initializer = std::get<ClassInitializerFunction>(loaded).function;
    test::Check(initializer.input.Captures().empty());
    if (argc == 4) {
      const auto& loaded_initializer = std::get<ClassInitializerFunction>(loaded);
      MethodConstants constants(*file, header, index, initializer.input.Method(), {});
      const ClassInitializerWitness unresolved{parent.values.initializers.calls[0], loaded_initializer};
      test::Check(std::get<ClassSelfOrderError>(ClassSelfOrder::Build(parent, {&unresolved, 1})) == ClassSelfOrderError::kObservation);
      const ClassInitializerWitness resolved{parent.values.initializers.calls[0], loaded_initializer, &constants};
      const auto checked = ClassSelfOrder::Build(parent, {&resolved, 1});
      test::Check(std::holds_alternative<ClassSelfOrder>(checked));
      const auto& ordered = std::get<ClassSelfOrder>(checked);
      test::Check(ordered.Stores(parent.values.graph).size() == 1);
      test::Check(std::holds_alternative<ClassSelfOrder>(ClassSelfOrder::Build(parent, {&resolved, 1})));

      ++constants.method.value;
      test::Check(std::get<ClassSelfOrderError>(ClassSelfOrder::Build(parent, {&resolved, 1})) == ClassSelfOrderError::kOwner);
      return 0;
    }
    const auto fields = ClosedClassFields::Build(initializer.values.graph);
    test::Check(std::holds_alternative<ClosedClassFields>(fields));
    test::Check(std::get<ClosedClassFields>(fields).Fields().size() == 1);
    unsigned writes = 0, returns = 0;
    for (const auto& operation : initializer.values.graph.ops) {
      if (operation.life != analysis::ValueLife::kLive) continue;
      if (std::holds_alternative<analysis::ValueOwnWrite>(operation.operation)) {
        const auto& stored = initializer.values.graph.uses[operation.first_use.value+1].operand;
        test::Check(std::get<analysis::SpecialValue>(stored) == analysis::SpecialValue::kUndefined); ++writes;
      } else if (std::holds_alternative<analysis::ValueReturn>(operation.operation)) ++returns;
      else test::Check(std::holds_alternative<analysis::ValueCopy>(operation.operation));
    }
    test::Check(writes == 1 && returns == 1);
    const ClassInitializerWitness witness{parent.values.initializers.calls[0],std::get<ClassInitializerFunction>(loaded)};
    const auto order = std::get<ClassSelfOrder>(ClassSelfOrder::Build(parent,{&witness,1}));
    test::Check(order.Stores(parent.values.graph).size() == 1);
    const auto read = [&](const ClassInitializerCall& call, const ClassSelfOrder::CheckWitness& check) {
      test::Check(call == witness.call);
      test::Check(!check(witness));
    };
    const auto from_reader = std::get<ClassSelfOrder>(ClassSelfOrder::Build(ClassCreator{parent}, read));
    test::Check(from_reader.Stores(parent.values.graph).size() == order.Stores(parent.values.graph).size());
    test::Check(from_reader.AllocatedBytes() == order.AllocatedBytes());
    const auto projection_allowed = ProjectClassMembers(parent.values.graph,parent.values.initializers.calls,parent.values.definitions.sites,&order);
    test::Check(std::holds_alternative<ClassProjection>(projection_allowed));
    const auto& projected_class = std::get<ClassProjection>(projection_allowed);
    const auto& self_store = order.Stores(parent.values.graph).front();
    test::Check(!projected_class.owners[self_store.store.value]);
    test::Check(projected_class.owners[witness.call.call.value] == witness.call.creation);
    test::Check(std::holds_alternative<ClassInitializerError>(ProjectClassMembers(parent.values.graph,parent.values.initializers.calls)));
    const auto prefixes = order.Prefixes(parent.input,parent.values.graph);
    test::Check(prefixes.size() == parent.input.Proof().locals.cells.size());
    test::Check(std::count_if(prefixes.begin(),prefixes.end(),[](const auto& value) { return value.has_value(); }) == 1);

    const auto copy = parent.values.graph; test::Check(order.Stores(copy).empty());
    test::Check(order.Prefixes(parent.input,copy).empty());
    test::Check(std::holds_alternative<ClassInitializerError>(ProjectClassMembers(copy,parent.values.initializers.calls,parent.values.definitions.sites,&order)));
    auto wrong = witness; ++wrong.call.method.value;
    test::Check(std::holds_alternative<ClassSelfOrderError>(ClassSelfOrder::Build(parent,{&wrong,1})));
    const ClassInitializerWitness repeated[]{witness,witness};
    test::Check(std::get<ClassSelfOrderError>(ClassSelfOrder::Build(parent,repeated)) == ClassSelfOrderError::kInput);
    auto& initializer_graph = std::get<ClassInitializerFunction>(loaded).function.values.graph;
    for (auto& operation : initializer_graph.ops) {
      auto* field = std::get_if<analysis::ValueOwnWrite>(&operation.operation);
      if (!field || operation.life != analysis::ValueLife::kLive) continue;
      const auto original_kind = field->kind; field->kind = analysis::OwnWriteKind::kStore;
      test::Check(std::get<ClassSelfOrderError>(ClassSelfOrder::Build(parent,{&witness,1})) == ClassSelfOrderError::kObservation);
      field->kind = original_kind;
    }
    auto& initializer_values = std::get<ClassInitializerFunction>(loaded).function.values;
    ++initializer_values.method.value;
    test::Check(std::get<ClassSelfOrderError>(ClassSelfOrder::Build(parent,{&witness,1})) == ClassSelfOrderError::kOwner);
    --initializer_values.method.value;

    test::Check(std::holds_alternative<ClassSelfOrder>(ClassSelfOrder::Build(parent,{&witness,1})));
    ++initializer_graph.revision.value;
    // A changed parent is not authorized by the retained arena-bound evidence.
    ++parent.values.graph.revision.value; test::Check(order.Stores(parent.values.graph).empty());
    --parent.values.graph.revision.value; --initializer_graph.revision.value;

    std::cout << "initializer: closed input, one undefined own-field write, no self read\n";
    return 0;
  }
  test::Check(argc == 1);
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(0,0,{false,false,false,false}));
  for (const auto mutation : {Mutation::kNone, Mutation::kOverwrite}) {
    auto body = Body(1, mutation);
    auto& region = body.tries.front();
    region.length += region.offset.value;
    region.offset = abc::CodeOffset{0};
    const auto profile = abc::ProfileId::kDynamic1301;
    const auto raw = EnvironmentCleanup::Build(body,profile,frame);
    test::Check(std::holds_alternative<CleanupFailure>(raw));
    const auto projected = CleanupBody::Project(body,profile,frame);
    test::Check(std::holds_alternative<CleanupBody>(projected) == (mutation == Mutation::kNone));
    test::Check(body.handlers.empty() == (mutation == Mutation::kNone));
  }
  {
    auto private_body = Body(1, Mutation::kPrivateCreate);
    const auto creation = private_body.tries.front().offset;
    const auto handler = private_body.handlers.front().offset;
    const auto profile = abc::ProfileId::kDynamic1301;
    const auto projection = std::get<CleanupBody>(CleanupBody::Project(private_body, profile, frame));
    const auto& proof = projection.Proof();
    test::Check(proof.Dispatch().Find(creation)->handler_pc == handler && proof.Matches(profile, frame));
    test::Check(!proof.Matches(abc::ProfileId::kDynamic1202, frame));
    test::Check(!proof.PrivateNamesAt(creation));
    const auto admitted = analysis::BuildSemanticMethod(private_body, profile, frame.registers);
    const auto& refusal = std::get<analysis::SemanticFailure>(admitted);
    test::Check(refusal.kind == analysis::SemanticError::kUnprovedPrivateName && refusal.pc == creation);
    const auto install = std::ranges::lower_bound(private_body.instructions, creation, {}, &abc::BodyInstruction::offset);
    const analysis::PrivateInstallationSite premise{creation, std::get<analysis::CreatePrivateNames>(
        analysis::LiftPrivateProperty(install->decoded, frame.registers))};
    const auto input = std::get<analysis::SemanticMethod>(analysis::BuildSemanticMethod(private_body,
        profile, frame.registers, {}, &frame, {}, std::span{&premise, 1}));
    const auto semantic = std::get<analysis::SemanticProof>(analysis::VerifySemanticSource(private_body,
        input, frame.registers, frame.locals));
    const auto graph = std::get<analysis::ValueProgram>(analysis::ImportNormalValues(private_body, input, semantic, frame));
    const auto failure = std::get<EvaluationFailure>(BuildEvaluationPlan(graph));
    test::Check(failure.kind == EvaluationError::kUnsupportedOperation && failure.evaluation.location.pc == creation);
  }
  for (const auto mutation : {Mutation::kPrivateClass, Mutation::kPrivateOverwrite}) {
    auto body = Body(1,mutation);
    const auto creation = body.tries.front().offset;
    const auto class_site = body.instructions[1].offset;
    const auto padded_frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(1,0,{false,false,false,false}));
    const auto projected = CleanupBody::Project(body,abc::ProfileId::kDynamic1301,padded_frame);
    const auto& proof = std::get<CleanupBody>(projected).Proof();
    const auto* site = proof.PrivateNamesAt(creation);
    test::Check(site && site->class_site == class_site && site->allocation.slots == 1);
    test::Check(site->direct_domains.size() == 1 && site->direct_domains.front() ==
        (mutation == Mutation::kPrivateClass ? analysis::ValueKinds::Hole() : analysis::ValueKinds::Unknown()));
    test::Check(!proof.PrivateNamesAt(class_site));
  }
  for (const auto publication : {Publication::kAfterPop,Publication::kCopiedPhi,Publication::kMixedPhi,
      Publication::kBeforeInstall,Publication::kDifferentClass,Publication::kRepeatedClass,Publication::kUnrelatedLoop}) {
    const auto body = Body(1,Mutation::kPrivateClass,publication);
    const auto padded_frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(2,0,{false,false,false,false}));
    const auto result = EnvironmentCleanup::Build(body,abc::ProfileId::kDynamic1301,padded_frame);
    test::Check(std::holds_alternative<EnvironmentCleanup>(result));
    const auto& proof = std::get<EnvironmentCleanup>(result);
    const auto* site = proof.PrivateNamesAt(body.tries.front().offset);
    test::Check(site != nullptr);
    const auto store = std::ranges::find_if(body.instructions,[](const auto& instruction) {
      return instruction.decoded.opcode == abc::Opcode::kSTMODULEVAR_IMM8;
    });
    test::Check(store != body.instructions.end());
    const bool expected = publication == Publication::kAfterPop ||
        publication == Publication::kCopiedPhi || publication == Publication::kUnrelatedLoop;
    test::Check(expected ? site->module_stores.size() == 1 && site->module_stores.front() == store->offset
                         : site->module_stores.empty());
    if (publication == Publication::kMixedPhi) {
      const auto uses = proof.PrivateClassUsesAt(site->class_site);
      test::Check(uses.size() == 1 && !uses.front().observer && !uses.front().prototype_key);
    }
  }
  for (const auto use : {ReceiverUse::kNamed,ReceiverUse::kComputed,ReceiverUse::kLateNamed,ReceiverUse::kValue}) {
    const auto body = Body(1,Mutation::kPrivateClass,Publication::kAfterPop,use);
    const auto padded_frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(2,0,{false,false,false,false}));
    const auto result = EnvironmentCleanup::Build(body,abc::ProfileId::kDynamic1301,padded_frame);
    test::Check(std::holds_alternative<EnvironmentCleanup>(result));
    const auto& proof = std::get<EnvironmentCleanup>(result);
    const auto* site = proof.PrivateNamesAt(body.tries.front().offset);
    test::Check(site && site->module_stores.size() == 1);
    const auto uses = proof.PrivateClassUsesAt(site->class_site);
    if (use == ReceiverUse::kLateNamed) {
      test::Check(uses.empty());
    } else {
      test::Check(uses.size() == 1 && uses.front().observer &&
          uses.front().observer->value < site->installation.value);
      test::Check(use == ReceiverUse::kValue ? !uses.front().prototype_key :
          uses.front().prototype_key == abc::PoolIndex{9} && uses.front().prototype_receivers_closed);
    }
  }
  for (const auto use : {ReceiverUse::kPrototypeMethod,ReceiverUse::kNestedCaptureHome,ReceiverUse::kRepeatedReadHome,ReceiverUse::kForeignHome,
      ReceiverUse::kPrototypeEscape,ReceiverUse::kMixedPrototypeEscape,ReceiverUse::kLatePrototypeEscape,
      ReceiverUse::kMemberEscape,ReceiverUse::kLateMemberEscape,ReceiverUse::kNestedMemberEscape,
      ReceiverUse::kMemberCall,ReceiverUse::kMixedMemberEscape,
      ReceiverUse::kAccessorResultEscape,ReceiverUse::kAccessorResultHome,ReceiverUse::kLocalMemberStore,
      ReceiverUse::kMemberCreatedInChildFrame,
      ReceiverUse::kLocalMemberRead,ReceiverUse::kMemberStoreToAncestor,ReceiverUse::kReplacedMemberStore,
      ReceiverUse::kMemberOverwrittenAfterInstall}) {
    const auto body = Body(1,Mutation::kPrivateClass,Publication::kAfterPop,use);
    const auto padded_frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(5,0,{false,false,false,false}));
    const auto result = EnvironmentCleanup::Build(body,abc::ProfileId::kDynamic1301,padded_frame);
    test::Check(std::holds_alternative<EnvironmentCleanup>(result));
    const auto& proof = std::get<EnvironmentCleanup>(result);
    const auto* site = proof.PrivateNamesAt(body.tries.front().offset);
    test::Check(site && site->module_stores.size()==1);
    const auto last_store = std::ranges::find_if(body.instructions | std::views::reverse,[](const auto& instruction) {
      return instruction.decoded.opcode == abc::Opcode::kSTMODULEVAR_IMM8;
    });
    test::Check(last_store != (body.instructions | std::views::reverse).end() &&
        site->module_stores.front() == last_store->offset);
    const auto uses = proof.PrivateClassUsesAt(site->class_site);
    const auto prototype = std::ranges::find_if(uses,[](const auto& read) {return read.prototype_key.has_value();});
    test::Check(prototype != uses.end());
    const bool retains_member = use==ReceiverUse::kLocalMemberStore || use==ReceiverUse::kMemberCreatedInChildFrame;
    const bool expected = use==ReceiverUse::kPrototypeMethod || use==ReceiverUse::kNestedCaptureHome ||
        use==ReceiverUse::kRepeatedReadHome ||
        use==ReceiverUse::kLatePrototypeEscape || use==ReceiverUse::kLateMemberEscape ||
        use==ReceiverUse::kAccessorResultHome || retains_member;
    for (const auto& read : uses)
      if (read.prototype_key) test::Check(read.prototype_receivers_closed==expected);
    const auto members = proof.PrivateMemberCreationsAt(site->class_site);
    if (use == ReceiverUse::kPrototypeMethod || use == ReceiverUse::kNestedCaptureHome ||
        use == ReceiverUse::kRepeatedReadHome) {
      test::Check(members.size() == 1 && members.front().prototype_key == abc::PoolIndex{9});
      test::Check(members.front().class_depth.value == (use == ReceiverUse::kNestedCaptureHome ? 1 : 0));
    } else if (use == ReceiverUse::kForeignHome) {
      test::Check(members.empty());
    }
    test::Check(site->retained_member.has_value() == retains_member);
    if (site->retained_member) {
      const auto& member = *site->retained_member;
      const auto op_at = [&](abc::CodeOffset pc) -> const abc::DecodedInstruction& {
        const auto found = std::ranges::lower_bound(body.instructions, pc, {}, &abc::BodyInstruction::offset);
        test::Check(found!=body.instructions.end() && found->offset==pc);
        return found->decoded;
      };
      const auto creation = std::get<analysis::FunctionCreation>(analysis::LiftFunctionCreation(op_at(member.creation)));
      const analysis::CapturedDepth depth{use==ReceiverUse::kMemberCreatedInChildFrame ? 1u : 0u};
      test::Check(member.slot==analysis::LexicalSlot{1} && member.class_depth==depth &&
          member.method==abc::PoolIndex{2} && member.method==creation.method &&
          op_at(member.store).opcode==abc::Opcode::kSTLEXVAR_IMM4_IMM4 &&
          member.creation < member.store && member.store < site->installation);
    }
  }
  for (const auto use : {ReceiverUse::kPrototypePublishedFirst,ReceiverUse::kPrototypePublishesReplacedInitializer,
      ReceiverUse::kConstructorCalledFirst,ReceiverUse::kConstructorCallsReplacedInitializer}) {
    const auto body = Body(1,Mutation::kPrivateClass,Publication::kAfterPop,use);
    const auto padded_frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(5,0,{false,false,false,false}));
    const auto result = EnvironmentCleanup::Build(body,abc::ProfileId::kDynamic1301,padded_frame);
    const auto& proof = std::get<EnvironmentCleanup>(result);
    const auto* site = proof.PrivateNamesAt(body.tries.front().offset);
    test::Check(site && site->module_stores.size()==1);
    if (use == ReceiverUse::kPrototypePublishedFirst || use == ReceiverUse::kConstructorCalledFirst)
      test::Check(site->retained_member && site->retained_member->slot==analysis::LexicalSlot{1});
    else
      test::Check(!site->retained_member);
  }
  for (const auto home : {HomeBase::kPrototype, HomeBase::kConstructor})
  for (const auto use : {ReceiverUse::kWriteBeforeInitializer,ReceiverUse::kWriteToFreshFrameAfterPublication,
      ReceiverUse::kWriteAfterPublication, ReceiverUse::kLocalMemberRead}) {
    const auto body = Body(1,Mutation::kPrivateClass,Publication::kAfterPop,use,{},home);
    const auto padded_frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(5,0,{false,false,false,false}));
    const auto result = EnvironmentCleanup::Build(body,abc::ProfileId::kDynamic1301,padded_frame);
    const auto& proof = std::get<EnvironmentCleanup>(result);
    const auto* site = proof.PrivateNamesAt(body.tries.front().offset);
    test::Check(site && site->module_stores.size()==1);
    test::Check(proof.EntryPreserves(*site,analysis::PrivateNameWindow{{0},1,0,{}}));
    if (use == ReceiverUse::kWriteAfterPublication || use == ReceiverUse::kLocalMemberRead)
      test::Check(!site->retained_member);
    else
      test::Check(site->retained_member && site->retained_member->slot==analysis::LexicalSlot{1});
  }
  {
    const auto body = Body(1,Mutation::kPrivateClass,Publication::kNone,ReceiverUse::kLatePrototypeEscape);
    const auto padded_frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(3,0,{false,false,false,false}));
    const auto result = EnvironmentCleanup::Build(body,abc::ProfileId::kDynamic1301,padded_frame);
    const auto& proof = std::get<EnvironmentCleanup>(result);
    const auto* site = proof.PrivateNamesAt(body.tries.front().offset);
    test::Check(site && site->module_stores.empty());
    const auto uses = proof.PrivateClassUsesAt(site->class_site);
    test::Check(uses.size()==1 && uses.front().prototype_key && uses.front().prototype_receivers_closed);
  }
  for (const auto heritage : {abc::Opcode::kLDHOLE, abc::Opcode::kLDNULL}) {
    const auto body = Body(1, Mutation::kPrivateClass, Publication::kAfterPop,
        ReceiverUse::kLocalMemberStore, heritage);
    const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(5, 0, {}));
    const auto checked = EnvironmentCleanup::Build(body, abc::ProfileId::kDynamic1301, frame);
    const auto& proof = std::get<EnvironmentCleanup>(checked);
    const auto* site = proof.PrivateNamesAt(body.tries.front().offset);
    test::Check(site && site->retained_member);
    if (heritage == abc::Opcode::kLDHOLE) test::Check(site->base_class && site->base_class->constructor == abc::PoolIndex{1});
    else test::Check(!site->base_class);
  }
  {
    auto body = Body(1, Mutation::kPrivateClass, Publication::kAfterPop,
        ReceiverUse::kLocalMemberStore);
    const auto installation = body.tries.front().offset;
    const auto handler = body.handlers.front().offset;
    body.instructions.erase(std::ranges::lower_bound(body.instructions, handler, {}, &abc::BodyInstruction::offset),
        body.instructions.end());
    body.tries.clear();
    body.handlers.clear();
    const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(5, 0, {}));
    const auto checked = EnvironmentCleanup::Build(body, abc::ProfileId::kDynamic1301, frame);
    const auto& proof = std::get<EnvironmentCleanup>(checked);
    const auto* site = proof.PrivateNamesAt(installation);
    test::Check(proof.Handlers().empty() && site && site->retained_member);
    test::Check(site->retained_member->slot == analysis::LexicalSlot{1});
  }
  for (const auto home : {HomeBase::kPrototype, HomeBase::kConstructor})
  for (const auto use : {ReceiverUse::kNone,ReceiverUse::kLocalMemberStore}) {
    const bool has_member_store = use == ReceiverUse::kLocalMemberStore;
    if (!has_member_store && home == HomeBase::kConstructor) continue;
    const auto padded_frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(3,0,{false,false,false,false}));
    std::uint64_t previous = 0;
    for (const auto count : {200U, 201U, 402U}) {
      const auto body = Body(count,Mutation::kPrivateClass,Publication::kAfterPop,use,{},home);
      const auto result = EnvironmentCleanup::Build(body,abc::ProfileId::kDynamic1301,padded_frame);
      test::Check(std::holds_alternative<EnvironmentCleanup>(result));
      const auto& proof = std::get<EnvironmentCleanup>(result);
      for (const auto& region : body.tries) {
        const auto* site = proof.PrivateNamesAt(region.offset);
        test::Check(site && site->direct_domains.size() == (has_member_store ? 2U : 1U) &&
            site->direct_domains.front() == analysis::ValueKinds::Hole() &&
            site->module_stores.size() == 1);
        if (has_member_store) {
          test::Check(site->direct_domains.back() == analysis::ValueKinds::Unknown());
          const auto uses = proof.PrivateClassUsesAt(site->class_site);
          test::Check(site->retained_member && site->retained_member->slot == analysis::LexicalSlot{1});
          if (home == HomeBase::kPrototype)
            test::Check(uses.size()==1 && uses.front().prototype_key && uses.front().prototype_receivers_closed);
          else
            test::Check(std::ranges::none_of(uses, [](const auto& use) { return use.prototype_key.has_value(); }));
        }
      }

    }
  }
  for (const auto profile : {abc::ProfileId::kDynamic1202,abc::ProfileId::kDynamic1206,abc::ProfileId::kDynamic1301}) {
    std::uint64_t previous = 0;
    for (const auto count : {1U,2U,200U,201U,402U}) {
      auto body = Body(count);
      const auto result = EnvironmentCleanup::Build(body,profile,frame);
      test::Check(std::holds_alternative<EnvironmentCleanup>(result));
      const auto& proof = std::get<EnvironmentCleanup>(result);
      const auto instructions = body.instructions.data();
      const auto projection = std::get<CleanupBody>(CleanupBody::Project(body,profile,frame));
      const auto& original = projection.Original();
      test::Check(body.instructions.data() == instructions && body.tries.empty() && body.handlers.empty());
      test::Check(original.tries.size() == count && original.instructions.size() == body.instructions.size());
      for (std::size_t i = 0; i < body.instructions.size(); ++i) {
        test::Check(original.instructions[i].offset == body.instructions[i].offset &&
            original.instructions[i].branch_target == body.instructions[i].branch_target &&
            original.instructions[i].decoded.opcode == body.instructions[i].decoded.opcode &&
            original.instructions[i].decoded.size == body.instructions[i].decoded.size);
      }
      for (const auto& pop : proof.Pops()) test::Check(projection.Kind(pop.instruction) == CleanupInstructionKind::kPop);
      for (const auto& handler : proof.Handlers()) test::Check(projection.Kind(handler.rethrow) == CleanupInstructionKind::kRethrow);

      test::Check(proof.Handlers().size() == count && proof.Pops().size() == count);
      for (unsigned i = 0; i < count; ++i) {
        test::Check(proof.Handlers()[i].pop_count == 1 && proof.Handlers()[i].first_pop == i);
        test::Check(body.instructions[proof.Pops()[i].allocation.value].decoded.opcode == abc::Opcode::kNEWLEXENV_IMM8);
        test::Check(body.instructions[proof.Pops()[i].instruction.value].offset == original.handlers[i].offset);
        test::Check(body.instructions[proof.Handlers()[i].rethrow.value].decoded.opcode == abc::Opcode::kTHROW_PREF_NONE);
      }

    }
    {
      auto body = Body(1);
      const auto projection = std::get<CleanupBody>(CleanupBody::Project(body,profile,frame));
      RouteInputIdentity identity; identity.profile = profile;
      const auto input = std::get<FunctionInput>(FunctionInput::Build(identity,{1},{2},body,frame,InputCaptureMode::kConditional));
      const auto values = std::get<FunctionValues>(BuildFunctionValues(input,body,frame));
      const auto control = std::get<ControlPlan>(BuildControlPlan(values.graph));
      const auto evaluation = std::get<EvaluationPlan>(BuildEvaluationPlan(values.graph));
      FunctionSyntax syntax{}; syntax.identity = identity; syntax.method = {1}; syntax.owner = {0};
      syntax.callable = CallableKind::kFunction; syntax.strictness = Strictness::kStrict; syntax.names = {u"observed"};
      std::vector<ExpressionConstant> constants(values.graph.ops.size());
      for (std::size_t i = 0; i < values.graph.ops.size(); ++i)
        if (std::holds_alternative<analysis::ValueGlobalRead>(values.graph.ops[i].operation)) constants[i] = NameId{0};
      auto tree = std::get<ConstructedFunction>(BuildFunctionTree(values.graph,control,evaluation,std::move(syntax),{constants,1})).tree;
      const auto sources = std::get<InstructionSources>(BuildInstructionSources(input,values.graph,tree,&projection));
      unsigned cleanup_count = 0;
      for (const auto& source : sources.occurrences) {
        const auto kind = projection.Kind({source.site.value});
        if (!kind) continue;
        test::Check(std::get<CleanupInstruction>(source.target).kind == *kind); ++cleanup_count;
      }
      test::Check(cleanup_count == 2);
      std::ostringstream generated;
      const GlobalScope globals{};
      const auto printed = std::get<PrintedFunction>(PrintFunctionTree(tree,generated, &globals));
      std::ostringstream serialized; tools::WriteTreePositions(serialized,tree,printed,&sources);
      const auto json = nlohmann::json::parse(serialized.str());
      unsigned mapped = 0;
      for (const auto& source : json.at("instruction_sources")) {
        const auto kind = projection.Kind({source.at("site").get<std::uint32_t>()});
        if (!kind) continue;
        test::Check(source.at("kind") == "environment_cleanup" && source.at("range").is_null());
        test::Check(source.at("cleanup") == (*kind == CleanupInstructionKind::kPop ? "pop" : "rethrow"));
        ++mapped;
      }
      test::Check(mapped == 2);

      auto other_body = Body(1,Mutation::kDoublePop);
      const auto other = std::get<CleanupBody>(CleanupBody::Project(other_body,profile,frame));
      test::Check(std::holds_alternative<InstructionSourceError>(BuildInstructionSources(input,values.graph,tree,&other)));
    }
    const auto nested_body = Body(1,Mutation::kDoublePop);
    const auto nested = std::get<EnvironmentCleanup>(EnvironmentCleanup::Build(nested_body,profile,frame));
    test::Check(nested.Handlers().size() == 1 && nested.Handlers()[0].pop_count == 2);
    test::Check(nested.Pops()[0].allocation.value > nested.Pops()[1].allocation.value);
    auto bounded_body = Body(1);
    const auto owned = std::get<CleanupBody>(CleanupBody::Project(bounded_body,profile,frame));

    bounded_body = Body(1);
    test::Check(std::holds_alternative<CleanupBody>(CleanupBody::Project(bounded_body,profile,frame)));
    bounded_body = Body(1);
    test::Check(bounded_body.tries.size() == 1 && bounded_body.handlers.size() == 1);
    const auto measured = std::get<EnvironmentCleanup>(EnvironmentCleanup::Build(bounded_body,profile,frame));

    for (const auto mutation : {Mutation::kOverwrite,Mutation::kReturn,Mutation::kEntry,
        Mutation::kOuterPop,Mutation::kDebugger,Mutation::kTyped})
      test::Check(std::holds_alternative<CleanupFailure>(EnvironmentCleanup::Build(Body(1,mutation),profile,frame)));
  }
}

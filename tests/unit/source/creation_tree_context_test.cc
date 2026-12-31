// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/creation_tree_context.h"
#include "../../../src/source/function_file.h"
#include "../../../src/source/evaluation_plan.h"
#include "../../../src/source/tree_structure.h"
#include "../../../src/source/syntax_resolution.h"
#include "../../../src/source/family_file.h"
#include "../../../src/source/family_tree.h"
#include "../../../src/source/family_print.h"
#include "../../../src/source/prepared_family.h"
#include "../../../src/source/family_emission.h"
#include "abcd/source/verified_function.h"
#include "abcd/source/tree_printer.h"
#include "abcd/source/class_method.h"
#include "analysis/ssa_fixture.h"
#include "source/native_actions.h"
#include "source/input_actions.h"
#include "../../../tools/tree_position_json.h"
#include <nlohmann/json.hpp>

#include <unistd.h>

#include <algorithm>
#include <limits>
#include <sstream>

namespace {
using namespace abcd;
using namespace abcd::analysis;
using namespace abcd::source;
enum class ChildBody { kEmpty, kReceiver, kCapture, kCell, kRecursive, kNestedWriter, kSnapshot, kDeferredCapture, kDispatch, kLiveReload };
enum class CellNames { kAbsent, kSource, kCollision, kReserved };
enum class CallerObject { kAbsent, kPrimitive, kMethod };
enum class SnapshotCase { kRead, kWrite, kPair, kBranch, kLoop, kSelf, kReceiver };
constexpr std::uint32_t kPool = 64, kCaller = 256, kTarget = 300, kWriter = 320,
    kRecord = 128, kCallerCode = 400, kCodePadding = 16;
constexpr unsigned kFunctionKindShift = 8;  // Pinned dynamic method access flags.
constexpr std::uint8_t kDefineFunction = 0x33, kWideFunction = 0x74,
    kDefineMethod = 0x34, kWideMethod = 0xbe, kReturnUndefined = 0x65;
constexpr std::uint16_t kWideCache = 0x1234;

void Uleb(std::vector<std::uint8_t>& out, std::uint32_t value) {
  constexpr std::uint8_t kPayloadMask = 0x7f, kContinuation = 0x80;
  constexpr unsigned kPayloadBits = 7;
  do {
    auto byte = static_cast<std::uint8_t>(value & kPayloadMask);
    value >>= kPayloadBits;
    if (value) byte |= kContinuation;
    out.push_back(byte);
  } while (value);
}
abc::CodeInfo AppendCode(std::vector<std::uint8_t>& file,
    const std::vector<std::uint8_t>& instructions, std::uint32_t arguments,
    std::uint32_t locals = 0) {
  const auto offset = static_cast<std::uint32_t>(file.size());
  Uleb(file, locals); Uleb(file, arguments);
  Uleb(file, static_cast<std::uint32_t>(instructions.size())); Uleb(file, 0);
  const auto start = static_cast<std::uint32_t>(file.size());
  file.insert(file.end(), instructions.begin(), instructions.end());
  return {{offset}, {start}, locals, arguments, static_cast<std::uint32_t>(instructions.size()), 0};
}

void Run(std::uint32_t count, abc::FunctionKind kind, ChildBody child,
         bool all_formats = false, std::uint8_t parameters = 0,
         CallerObject object = CallerObject::kAbsent,
         SnapshotCase snapshot_case = SnapshotCase::kRead, std::ostream* evidence = nullptr,
         bool deferred_writer = false, CellNames cell_names = CellNames::kAbsent) {
  std::vector<std::uint8_t> bytes(kCallerCode);
  constexpr unsigned kByteBits = 8;
  for (unsigned i = 0; i < sizeof(kTarget); ++i)
    bytes[kPool + i] = static_cast<std::uint8_t>(kTarget >> (kByteBits * i));
  if (child == ChildBody::kNestedWriter)
    for (unsigned i = 0; i < sizeof(kWriter); ++i)
      bytes[kPool + sizeof(kTarget) + i] = static_cast<std::uint8_t>(kWriter >> (kByteBits * i));
  std::vector<std::uint8_t> caller;
  if (object != CallerObject::kAbsent) {
    constexpr std::uint32_t kLiteral = 80, kKey = 112, kTaggedPairEntries = 4;
    const auto word = [&](std::size_t at, std::uint32_t value) {
      for (unsigned i = 0; i < sizeof(value); ++i)
        bytes[at + i] = static_cast<std::uint8_t>(value >> (kByteBits * i));
    };
    word(kPool + sizeof(std::uint32_t), kLiteral);
    word(kLiteral, kTaggedPairEntries);
    auto at = kLiteral + sizeof(std::uint32_t);
    bytes[at++] = static_cast<std::uint8_t>(abc::LiteralTag::kString);
    word(at, kKey); at += sizeof(std::uint32_t);
    bytes[at++] = static_cast<std::uint8_t>(object == CallerObject::kMethod
        ? abc::LiteralTag::kMethod : abc::LiteralTag::kInteger);
    word(at, object == CallerObject::kMethod ? kTarget : 42);
    constexpr std::uint8_t kOneAsciiUnit = 3;
    bytes[kKey] = kOneAsciiUnit; bytes[kKey + 1] = 'x';
    constexpr std::uint8_t kObjectWithBuffer = 0x07;
    // Repeat the same primitive pool entry to exercise occurrence accounting.
    for (std::uint32_t i = 0; i < count; ++i)
      caller.insert(caller.end(), {kObjectWithBuffer, 0, 1, 0});
  }
  if (child == ChildBody::kDeferredCapture) caller.insert(caller.end(), {0x09, 1});
  std::vector<std::uint32_t> pcs;
  for (std::uint32_t i = 0; i < count; ++i) {
    pcs.push_back(static_cast<std::uint32_t>(caller.size()));
    if (all_formats && i == 1)
      caller.insert(caller.end(), {kWideFunction, static_cast<std::uint8_t>(kWideCache),
          static_cast<std::uint8_t>(kWideCache >> kByteBits), 0, 0, parameters});
    else if (all_formats && i == 2) caller.insert(caller.end(), {kDefineMethod, 2, 0, 0, parameters});
    else if (all_formats && i == 3)
      caller.insert(caller.end(), {kWideMethod, static_cast<std::uint8_t>(kWideCache),
          static_cast<std::uint8_t>(kWideCache >> kByteBits), 0, 0, parameters});
    else caller.insert(caller.end(), {kDefineFunction, 1, 0, 0, parameters});
  }
  if (child == ChildBody::kDeferredCapture) caller.insert(caller.end(), {0x00, 0x3d, 0});
  caller.push_back(kReturnUndefined);
  constexpr std::uint32_t kImplicitArguments = 3;
  const auto caller_code = AppendCode(bytes, caller, kImplicitArguments);
  bytes.resize(bytes.size() + kCodePadding);
  constexpr std::uint8_t kLoad = 0x60, kReturn = 0x64, kReceiver = 2,
      kReadCell = 0x3c, kStoreCell = 0x3d, kPush = 0x09, kUndefined = 0x00, kPop = 0x69;
  std::vector<std::uint8_t> target;
  const bool dispatch = child == ChildBody::kDispatch || child == ChildBody::kLiveReload;
  constexpr std::uint8_t kLocals = 3;
  switch (child) {
    case ChildBody::kDispatch:
    case ChildBody::kLiveReload: {
      using O = abc::Opcode;
      const auto op = [](O value) { return static_cast<std::uint8_t>(value); };
      // The initial key selects the capture arm. Later selections use
      // the parameter and may return the saved capture through the join.
      target = {op(O::kSTA_V8), 2, kLoad, 2, op(O::kLDAI_IMM32), 7, 0, 0, 0, op(O::kSTA_V8), 1,
          op(O::kJMP_IMM8), 6, kLoad, kLocals + kImplicitArguments, op(O::kSTA_V8), 1,
          op(O::kLDAI_IMM32), 7, 0, 0, 0, op(O::kSTRICTNOTEQ_IMM8_V8), 0, 1,
          op(O::kJEQZ_IMM8), 5, kLoad, 2, kReturn, kLoad, 2,
          child == ChildBody::kDispatch ? kReadCell : op(O::kSTA_V8), 0,
          op(O::kSTA_V8), 2, op(O::kJMP_IMM8), static_cast<std::uint8_t>(-23)};
      break;
    }
    case ChildBody::kSnapshot:
      if (snapshot_case == SnapshotCase::kLoop) {
        test::Check(parameters >= 2);
        const auto op = [](abc::Opcode value) { return static_cast<std::uint8_t>(value); };
        constexpr std::uint8_t kSecondParameter = kImplicitArguments + 1;
        // Two iterations: each snapshot becomes the next value of parameter 1.
        // Taken exit is PC 15; the backedge at PC 13 targets the snapshot at 3.
        constexpr std::uint8_t kExitDelta = 7;
        constexpr auto kBackDelta = static_cast<std::uint8_t>(-10);
        target = {op(abc::Opcode::kLDTRUE), op(abc::Opcode::kSTA_V8), kImplicitArguments,
            op(abc::Opcode::kGETUNMAPPEDARGS), op(abc::Opcode::kSTA_V8), kSecondParameter,
            kLoad, kImplicitArguments, op(abc::Opcode::kJEQZ_IMM8), kExitDelta,
            op(abc::Opcode::kLDFALSE), op(abc::Opcode::kSTA_V8), kImplicitArguments,
            op(abc::Opcode::kJMP_IMM8), kBackDelta};
      } else if (snapshot_case == SnapshotCase::kBranch) {
        test::Check(parameters != 0);
        constexpr std::uint8_t kElseDelta = 11, kJoinDelta = 9, kThenValue = 37, kElseValue = 42;
        const auto op = [](abc::Opcode value) { return static_cast<std::uint8_t>(value); };
        target = {kLoad, kImplicitArguments, op(abc::Opcode::kJEQZ_IMM8), kElseDelta,
            op(abc::Opcode::kLDAI_IMM32), kThenValue, 0, 0, 0,
            op(abc::Opcode::kSTA_V8), kImplicitArguments, op(abc::Opcode::kJMP_IMM8), kJoinDelta,
            op(abc::Opcode::kLDAI_IMM32), kElseValue, 0, 0, 0,
            op(abc::Opcode::kSTA_V8), kImplicitArguments};
      } else if (snapshot_case != SnapshotCase::kRead) {
        test::Check(parameters != 0);
        if (snapshot_case == SnapshotCase::kWrite) {
          constexpr std::uint8_t kUpdatedValue = 37;
          target = {static_cast<std::uint8_t>(abc::Opcode::kLDAI_IMM32), kUpdatedValue, 0, 0, 0};
        } else if (snapshot_case == SnapshotCase::kSelf)
          target = {static_cast<std::uint8_t>(abc::Opcode::kLDFUNCTION)};
        else if (snapshot_case == SnapshotCase::kReceiver) target = {kLoad, kReceiver};
        else target = {static_cast<std::uint8_t>(abc::Opcode::kGETUNMAPPEDARGS)};
        target.insert(target.end(), {static_cast<std::uint8_t>(abc::Opcode::kSTA_V8), kImplicitArguments});
      }
      target.insert(target.end(), {static_cast<std::uint8_t>(abc::Opcode::kGETUNMAPPEDARGS), kReturn}); break;
    case ChildBody::kEmpty: target = {kReturnUndefined}; break;
    case ChildBody::kReceiver: target = {kLoad, kReceiver, kReturn}; break;
    case ChildBody::kDeferredCapture:
    case ChildBody::kCapture: target = {kReadCell, 0, kReturn}; break;
    case ChildBody::kCell:
      target = {kPush, 1, kUndefined, kStoreCell, 0, kReadCell, 0, kPop, kReturn}; break;
    case ChildBody::kRecursive:
      target = {kDefineFunction, 0, 0, 0, parameters, kReturnUndefined}; break;
    case ChildBody::kNestedWriter:
      target = {kPush, 1, kUndefined, kStoreCell, 0,
          kDefineFunction, 0, 1, 0, 0, kPop, kReturnUndefined}; break;
  }
  if (deferred_writer) {
    test::Check(child == ChildBody::kNestedWriter);
    // Capture first, initialize privately, then return the actual closure.
    target = {kPush, 1, kDefineFunction, 0, 1, 0, 0, 0x61, 0,
        kLoad, static_cast<std::uint8_t>(kImplicitArguments),
        kStoreCell, 0, kLoad, 0, kPop, kReturn};
  }
  if (cell_names != CellNames::kAbsent) {
    test::Check(object == CallerObject::kAbsent &&
        (child == ChildBody::kCell || child == ChildBody::kNestedWriter));
    // Genuine named allocation metadata; the same decoded family owns storage
    // and captures. Reserved/colliding hints must not change binding identity.
    constexpr std::uint32_t kScopeLiteral = 80, kScopeName = 112;
    constexpr std::uint32_t kTaggedScopeEntries = 6, kOneSlot = 1;
    const std::uint8_t pool_slot = child == ChildBody::kNestedWriter ? 2 : 1;
    const auto word = [&](std::size_t at, std::uint32_t value) {
      for (unsigned i = 0; i < sizeof(value); ++i)
        bytes[at + i] = static_cast<std::uint8_t>(value >> (kByteBits * i));
    };
    word(kPool + pool_slot * sizeof(std::uint32_t), kScopeLiteral);
    word(kScopeLiteral, kTaggedScopeEntries);
    auto at = kScopeLiteral + sizeof(std::uint32_t);
    bytes[at++] = static_cast<std::uint8_t>(abc::LiteralTag::kInteger);
    word(at, kOneSlot); at += sizeof(std::uint32_t);
    bytes[at++] = static_cast<std::uint8_t>(abc::LiteralTag::kString);
    word(at, kScopeName); at += sizeof(std::uint32_t);
    bytes[at++] = static_cast<std::uint8_t>(abc::LiteralTag::kInteger);
    word(at, 0);
    const std::string name = cell_names == CellNames::kSource ? "restoredValue" :
        cell_names == CellNames::kCollision ? "child" : "eval";
    bytes[kScopeName] = static_cast<std::uint8_t>(name.size() * 2 + 1);
    std::copy(name.begin(), name.end(), bytes.begin() + kScopeName + 1);
    target.erase(target.begin(), target.begin() + 2);
    target.insert(target.begin(), {static_cast<std::uint8_t>(
        abc::Opcode::kNEWLEXENVWITHNAME_IMM8_ID16), 1, pool_slot, 0});
  }
  const auto target_code = AppendCode(bytes, target, kImplicitArguments + parameters, dispatch ? kLocals : 0);
  std::optional<abc::CodeInfo> writer_code;
  const auto anonymous_name = static_cast<std::uint32_t>(bytes.size());
  bytes.insert(bytes.end(), {1, 0, 3, 0x61, 0});
  if (child == ChildBody::kNestedWriter)
    writer_code = AppendCode(bytes, deferred_writer ? std::vector<std::uint8_t>{kReadCell, 0, kReturn} :
        std::vector<std::uint8_t>{kUndefined, kStoreCell, 0, kReadCell, 0, kReturn}, kImplicitArguments);
  char path[] = "/tmp/abcd-creation-tree-XXXXXX";
  const int fd = mkstemp(path);
  test::Check(fd >= 0 && write(fd, bytes.data(), bytes.size()) == static_cast<ssize_t>(bytes.size()));
  test::Check(close(fd) == 0);
  auto opened = corpus::AbcFile::Open(path);
  const auto& file = *std::get<std::unique_ptr<corpus::AbcFile>>(opened);
  abc::Header header;
  header.kind = abc::AbcKind::kDynamic; header.layout = abc::DynamicLayout{};
  header.profile = abc::ProfileId::kDynamic1206; header.version = {12, 0, 6, 0}; header.file_size = bytes.size();
  abc::MetadataIndex index;
  index.regions.push_back({kCaller, kCallerCode, {},
      {cell_names != CellNames::kAbsent ? (writer_code ? 3U : 2U) :
          object == CallerObject::kAbsent && !writer_code ? 1U : 2U, kPool}, {}, {}});
  index.methods.resize(writer_code ? 3 : 2);
  index.methods[0].offset = {kCaller}; index.methods[0].code = caller_code;
  index.methods[1].offset = {kTarget}; index.methods[1].code = target_code;
  for (auto& method : index.methods) method.owner_offset = {kRecord};
  index.methods[1].name = "child"; index.methods[1].name_utf16_length = 5;
  index.methods[1].access_flags = static_cast<std::uint32_t>(kind) << kFunctionKindShift;
  if (writer_code) {
    index.methods[2].offset = {kWriter}; index.methods[2].code = *writer_code;
    index.methods[2].name = "writer"; index.methods[2].name_utf16_length = 6;
    index.methods[2].access_flags = static_cast<std::uint32_t>(abc::FunctionKind::kBaseConstructor) << kFunctionKindShift;
  }
  const auto lookup = std::get<abc::MethodLookup>(abc::MethodLookup::Build(index.methods));
  const auto sites = std::get<FunctionCreationSites>(FunctionCreationSites::Build(file, header, index, lookup));
  const auto range = sites.Find({kTarget});
  test::Check(range.count == count + (child == ChildBody::kRecursive ? 1 : 0) && sites.Find({kCaller}).count == 0);
  for (std::uint32_t i = 0; i < count; ++i) {
    const auto* site = sites.At({range.first.value + i});
    test::Check(site && site->target == abc::EntityOffset{kTarget} && site->creator == abc::EntityOffset{kCaller} &&
        site->pc.value == pcs[i] && site->resolved.position == abc::MethodPosition{1});
    if (all_formats && (i == 1 || i == 3)) test::Check(site->creation.cache_slot == kWideCache);
    test::Check(site->creation.kind == (all_formats && i >= 2 ? CreationKind::kMethod : CreationKind::kFunction));
    test::Check(sites.FindOccurrence({kTarget}, {kCaller}, {pcs[i]}) == FunctionSiteId{range.first.value + i});
    test::Check(!sites.FindOccurrence({kTarget}, {kCaller}, {pcs[i] + 1}));
  }
  test::Check(!sites.FindOccurrence({kCaller}, {kCaller}, {}));

  test::Check(std::holds_alternative<FunctionCreationSites>(FunctionCreationSites::Build(file, header, index, lookup)));
  std::optional<PreparedFamily> retained_family;
  std::string retained_source;
  {
    const auto roles = std::get<MethodRoleIndex>(MethodRoleIndex::Build(file, header, index, lookup));
    auto identity = MakeRouteInputIdentity(std::get<corpus::FileFingerprint>(file.Fingerprint()), header);
    if (dispatch) {
      for (auto contract : {SourceContract::kLanguageSourceV9, SourceContract::kLanguageSourceV10}) {
        identity.contract = contract;
        const FunctionContext context{std::get<CreationTreeContext>(CreationTreeContext::Resolve(
            file, header, index, lookup, roles, sites, range.first, identity))};
        auto values = ReadFunctionValues(file, header, index, {1}, identity,
            InputCaptureMode::kConditional, nullptr, &context);
        if (contract == SourceContract::kLanguageSourceV9 || child == ChildBody::kLiveReload) {
          const auto& failure = std::get<FunctionInputFailure>(std::get<FunctionFileFailure>(values));
          test::Check(std::get<SemanticProofFailure>(failure.cause).kind == SemanticProofError::kInternalValue);
          continue;
        }
        const auto& input = std::get<FileFunction>(values).input;
        test::Check(input.MatchesOwner(context) && input.Captures().size() == 1);
        test::Check(input.Captures().front().cell.depth.value == 0 &&
                    input.Captures().front().cell.slot.value == 0);
        const auto accesses = input.CaptureAccesses();
        test::Check(accesses.size() == 1 && accesses.front().kind == LocalAccessKind::kLoad &&
                    input.Input().instructions[accesses.front().instruction.value].pc.value == 32);
      }
      test::Check(unlink(path) == 0);
      return;
    }
    if (child == ChildBody::kSnapshot) identity.contract = SourceContract::kLanguageSourceV5;  // Pinned ABI oracle.
    if (child == ChildBody::kSnapshot) {
      const auto decoded = std::get<abc::MethodBody>(
          abc::DecodeMethodBody(file, header.profile, target_code));
      const FunctionContext context{std::get<CreationTreeContext>(CreationTreeContext::Resolve(
          file, header, index, lookup, roles, sites, range.first, identity))};
      const auto missing = FunctionInput::Build(identity, {kTarget}, {kRecord},
          decoded, context.Frame(), InputCaptureMode::kClosed);
      test::Check(std::get<SemanticProofFailure>(
          std::get<FunctionInputFailure>(missing).cause).kind == SemanticProofError::kArgumentOwner);
      const auto owned = FunctionInput::Build(identity, {kTarget}, {kRecord},
          decoded, context.Frame(), InputCaptureMode::kClosed, &context);
      test::Check(std::holds_alternative<FunctionInput>(owned));
      test::Check(std::get<FunctionInput>(owned).MatchesOwner(context));
      test::Check(std::get<FunctionInput>(owned).Proof().arguments->frame == context.Frame());
      // A checked input is not yet an executable body or an AST certificate.
      const auto values = ReadFunctionValues(file, header, index, {1}, identity,
          InputCaptureMode::kClosed, nullptr, &context);
      test::Check(std::holds_alternative<FileFunction>(values));
      const auto& graph = std::get<FileFunction>(values).values.graph;
      test::Check(graph.arguments && graph.arguments->frame == context.Frame());
      const auto evaluation = BuildEvaluationPlan(graph);
      test::Check(std::holds_alternative<EvaluationPlan>(evaluation));
      test::Check(std::get<EvaluationPlan>(evaluation).arguments == graph.arguments);
      const auto prepared = PreparedFamily::PrepareCreated(file, header, index, lookup,
          roles, sites, range.first, identity, {});
      test::Check(std::holds_alternative<FamilyPrepareFailure>(prepared));
      {
        test::Check(std::holds_alternative<FamilyEnclosureFailure>(
            std::get<FamilyPrepareFailure>(prepared).cause));
        const HostArgumentSnapshotBinding factory{u"snapshotArguments", ArgumentSnapshotAbi::kV7CurrentSlots};
        GlobalScope globals{}; globals.argument_snapshot_binding = &factory;
        const FamilyDestination destination{Strictness::kStrict, &globals};
        if (context.Callable() == CallableKind::kArrow) {
          const auto accepted = PreparedFamily::PrepareCreated(file, header, index, lookup,
              roles, sites, range.first, identity, destination);
          test::Check(std::holds_alternative<PreparedFamily>(accepted));
          auto historical = identity;
          historical.contract = SourceContract::kLanguageSourceV5;
          const auto old_ready = PreparedFamily::PrepareCreated(file, header, index,
              lookup, roles, sites, range.first, historical, destination);
          test::Check(std::holds_alternative<PreparedFamily>(old_ready));
          std::ostringstream retained;
          test::Check(!std::holds_alternative<FamilyPrepareFailure>(
              std::get<PreparedFamily>(old_ready).PrintDraft(destination, retained)) &&
              !retained.str().empty());
        }
        auto complete = PreparedFamily::PrepareCreated(file, header, index, lookup,
            roles, sites, range.first, identity, destination);
        test::Check(std::holds_alternative<PreparedFamily>(complete));
        const auto& ready = std::get<PreparedFamily>(complete);
        test::CheckInputActions(ready.Family().members[0].tree,*ready.Family().members[0].flow.original);
        if (context.Callable() == CallableKind::kArrow) {
          const auto& tree = ready.Family().members[0].tree;

          std::ostringstream permitted;
          test::Check(!std::holds_alternative<FamilyPrepareFailure>(ready.PrintDraft(destination, permitted)) &&
              !permitted.str().empty());
          test::Check(tree.callable == CallableKind::kArrow && tree.invocation ==
              (snapshot_case == SnapshotCase::kReceiver ? InvocationForm::kReceiverMethod : InvocationForm::kArrowMethod));
          auto forged = tree; forged.invocation = InvocationForm::kDeclared;
          test::Check(std::holds_alternative<TreeStructureError>(VerifyTreeStructure(forged)));
          test::Check(std::holds_alternative<FunctionAbiError>(
              BuildFunctionAbi(graph, forged, context.Frame(), context.Length())));
          forged = tree; forged.callable = CallableKind::kFunction;
          test::Check(std::holds_alternative<TreeStructureError>(VerifyTreeStructure(forged)));
          test::Check(std::holds_alternative<FunctionAbiError>(
              BuildFunctionAbi(graph, forged, context.Frame(), context.Length())));
          forged = tree; forged.inferred_name.reset();
          test::Check(std::holds_alternative<TreeStructureError>(VerifyTreeStructure(forged)));
          if (snapshot_case == SnapshotCase::kReceiver) {
            forged = tree;
            forged.invocation = InvocationForm::kArrowMethod;
            test::Check(std::holds_alternative<TreeStructureError>(VerifyTreeStructure(forged)));
            test::Check(std::holds_alternative<FunctionAbiError>(
                BuildFunctionAbi(graph, forged, context.Frame(), context.Length())));
          } else if (parameters != 0) {
            forged = tree;
            for (const auto& node : tree.expressions)
              if (const auto* snapshot = std::get_if<ArgumentSnapshotExpr>(&node.expression)) {
                const auto leaf = tree.arguments[snapshot->slots.first];
                forged.expressions[leaf.value].expression = ThisExpr{tree.owner};
                break;
              }
            test::Check(std::holds_alternative<TreeStructureError>(VerifyTreeStructure(forged)));
            test::Check(std::holds_alternative<FunctionAbiError>(
                BuildFunctionAbi(graph, forged, context.Frame(), context.Length())));
            if (snapshot_case == SnapshotCase::kRead) {
              auto wrong_entry = graph;
              bool replaced = false;
              for (auto& value : wrong_entry.values)
                if (auto* entry = std::get_if<EntryDefinition>(&value.origin))
                  if (std::holds_alternative<ParameterEntry>(*entry)) {
                    *entry = NewTargetEntry{}; replaced = true; break;
                  }
              test::Check(replaced && std::get<FunctionAbiError>(
                  BuildFunctionAbi(wrong_entry, tree, context.Frame(), context.Length())) == FunctionAbiError::kEntry);
            }
          }
        }
        const auto control = std::get<ControlPlan>(BuildControlPlan(graph));
        const std::vector<ExpressionConstant> constants(graph.ops.size());
        const auto& plan = std::get<EvaluationPlan>(evaluation);
        test::Check(std::holds_alternative<TreeSemantics>(VerifyTreeSemantics(
            graph, control, plan, ready.Family().members[0].tree, {constants})));
        auto malformed = ready.Family().members[0].tree;
        malformed.identity.contract = static_cast<SourceContract>(0);
        test::Check(std::holds_alternative<TreeStructureError>(VerifyTreeStructure(malformed)));
        if (parameters > 1) {
          malformed = ready.Family().members[0].tree;
          for (const auto& node : malformed.expressions)
            if (const auto* snapshot = std::get_if<ArgumentSnapshotExpr>(&node.expression)) {
              std::swap(malformed.arguments[snapshot->slots.first], malformed.arguments[snapshot->slots.first + 1]);
              break;
            }
          test::Check(std::holds_alternative<TreeSemanticError>(VerifyTreeSemantics(
              graph, control, plan, malformed, {constants})));
        }
        malformed = ready.Family().members[0].tree;
        for (auto& node : malformed.expressions)
          if (auto* snapshot = std::get_if<ArgumentSnapshotExpr>(&node.expression)) {
            ++snapshot->owner.value;
            break;
          }
        test::Check(std::holds_alternative<TreeStructureError>(VerifyTreeStructure(malformed)));
        std::ostringstream output;
        const auto printed = ready.PrintDraft(destination, output);
        test::Check(std::holds_alternative<PrintedFamilyDraft>(printed));
        const auto& draft = std::get<PrintedFamilyDraft>(printed);
        test::Check(draft.members.size() == 1 && draft.members[0].argument_snapshot_binding &&
            draft.members[0].argument_snapshot_binding->name == factory.name);
        std::ostringstream positions;
        test::Check(ready.Family().members[0].sources.has_value());
        tools::WriteTreePositions(positions, ready.Family().members[0].tree, draft.members[0],
            &*ready.Family().members[0].sources);
        if (evidence) {
          auto sites = nlohmann::json::array();
          for (std::size_t i = 0; i < decoded.instructions.size(); ++i)
            if (decoded.instructions[i].decoded.opcode == abc::Opcode::kGETUNMAPPEDARGS)
              sites.push_back({{"instruction", i}, {"pc", decoded.instructions[i].offset.value}});
          *evidence << nlohmann::json{{"source", output.str()}, {"parameters", parameters},
              {"arrow", context.Callable() == CallableKind::kArrow},
              {"receiver_parameter", snapshot_case == SnapshotCase::kReceiver},
              {"self_parameter", snapshot_case == SnapshotCase::kSelf},
              {"writes_parameter", snapshot_case == SnapshotCase::kWrite},
              {"branch_parameter", snapshot_case == SnapshotCase::kBranch},
              {"loop_snapshots", snapshot_case == SnapshotCase::kLoop},
              {"nested_snapshot", snapshot_case == SnapshotCase::kPair}, {"snapshots", sites},
              {"positions", nlohmann::json::parse(positions.str())}} << '\n';
        }
        std::ostringstream rejected;
        test::Check(std::holds_alternative<FamilyPrepareFailure>(ready.PrintDraft(
            {Strictness::kStrict, nullptr}, rejected)) && rejected.str().empty());
        const std::string_view shadow[]{"snapshotArguments"};
        globals.enclosing_bindings = shadow;
        test::Check(std::holds_alternative<FamilyPrepareFailure>(ready.CheckDestination(destination)));
        globals.enclosing_bindings = {};
        if (parameters != 0) {
          const auto& tree = ready.Family().members[0].tree;
          const HostArgumentSnapshotBinding collision{
              tree.names[tree.symbols[tree.parameters[0].symbol.value].name.value], ArgumentSnapshotAbi::kV7CurrentSlots};
          globals.argument_snapshot_binding = &collision;
          test::Check(std::holds_alternative<FamilyPrepareFailure>(ready.CheckDestination(destination)));
        }
        const HostArgumentSnapshotBinding invalid{u"arguments", ArgumentSnapshotAbi::kV7CurrentSlots};
        globals.argument_snapshot_binding = &invalid;
        test::Check(std::holds_alternative<FamilyPrepareFailure>(ready.CheckDestination(destination)));
        globals.argument_snapshot_binding = &factory;
        std::ostringstream sealed_output;
        const auto emission = FamilyEmission::Write(std::get<PreparedFamily>(std::move(complete)),
            destination, sealed_output, {});
        test::Check(std::holds_alternative<FamilyEmission>(emission) && sealed_output.str() == output.str());
        for (const auto& receipt : std::get<FamilyEmission>(emission).Receipts())
          test::Check(receipt.coverage == Coverage::kComplete && !ValidateRouteReceipt(receipt));
      }
      auto changed = identity;
      ++changed.file_size;
      test::Check(std::get<FunctionInputError>(std::get<FunctionInputFailure>(
          FunctionInput::Build(changed, {kTarget}, {kRecord}, decoded, context.Frame(),
              InputCaptureMode::kClosed, &context)).cause) == FunctionInputError::kOwner);
      test::Check(std::get<FunctionInputError>(std::get<FunctionInputFailure>(
          FunctionInput::Build(identity, {kCaller}, {kRecord}, decoded, context.Frame(),
              InputCaptureMode::kClosed, &context)).cause) == FunctionInputError::kOwner);
      auto wrong_frame = context.Frame();
      ++wrong_frame.locals;
      test::Check(std::get<FunctionInputError>(std::get<FunctionInputFailure>(
          FunctionInput::Build(identity, {kTarget}, {kRecord}, decoded, wrong_frame,
              InputCaptureMode::kClosed, &context)).cause) == FunctionInputError::kOwner);
      if (count > 1) {
        const FunctionContext other{std::get<CreationTreeContext>(CreationTreeContext::Resolve(
            file, header, index, lookup, roles, sites, {range.first.value + 1}, identity))};
        test::Check(!std::get<FunctionInput>(owned).MatchesOwner(other));
      }
      test::Check(unlink(path) == 0);
      return;
    }
    const auto family_result = ReadFunctionFamily(file, header, index, lookup, roles, sites, {0}, identity);
    const bool family_refuses = all_formats || child == ChildBody::kCapture || child == ChildBody::kRecursive ||
        (object == CallerObject::kMethod && count != 0);
    test::Check(std::holds_alternative<FamilyFileFailure>(family_result) == family_refuses);
    if (object == CallerObject::kMethod && count != 0) {
      const auto& failure = std::get<FamilyFileFailure>(family_result);
      // METHOD without METHOD_AFFILIATE is not a v7 ExtractObjectDatas method
      // entry: the methods-enabled buffer reader refuses its shape.
      test::Check(std::get<BodyEmitFailure>(failure.cause).object_error == ObjectBufferError::kShape &&
          failure.creation_pc == abc::CodeOffset{0});
      const auto rejected = CreationTreeContext::Resolve(
          file, header, index, lookup, roles, sites, range.first, identity);
      test::Check(std::get<CreationContextError>(
          std::get<CreationContextFailure>(rejected).error) == CreationContextError::kRole);
      test::Check(unlink(path) == 0);
      return;
    }
    if (child == ChildBody::kRecursive) {
      const auto& failure = std::get<FamilyFileFailure>(family_result);
      test::Check(std::get<FamilyFileError>(failure.cause) == FamilyFileError::kRecursiveCreation &&
          failure.method == abc::EntityOffset{kTarget} && failure.parent == abc::EntityOffset{kTarget} && failure.creation_pc == abc::CodeOffset{0});
    }
    if (!family_refuses) {
      const auto& family = std::get<FileFamily>(family_result);
      const std::uint32_t stride = writer_code ? 2 : 1;
      // Occurrence indices stay rooted at zero while all evaluated child
      // owners move together, including repeated methods and forwarded cells.
      constexpr FunctionOwnerId first_owner{37};
      const auto shifted = std::get<FileFamily>(ReadFunctionFamily(file, header, index,
          lookup, roles, sites, {0}, identity, nullptr, nullptr, {},
          FamilyClassMode::kReject, nullptr, first_owner));
      test::Check(shifted.members.size() == family.members.size() &&
          shifted.Owner(FileFamily::kRoot) == first_owner);
      for (std::uint32_t i = 0; i < count; ++i)
        test::Check(shifted.members[0].children[i].child ==
            FunctionOwnerId{first_owner.value + i * stride + 1} &&
            shifted.members[i * stride + 1].incoming->parent == FileFamily::kRoot);
      const auto boundary = ReadFunctionFamily(file, header, index, lookup, roles,
          sites, {0}, identity, nullptr, nullptr, {}, FamilyClassMode::kReject,
          nullptr, {std::numeric_limits<std::uint32_t>::max()});
      if (count == 0) test::Check(std::get<FileFamily>(boundary).Owner(FileFamily::kRoot).value ==
          std::numeric_limits<std::uint32_t>::max());
      else test::Check(std::get<FamilyFileError>(std::get<FamilyFileFailure>(boundary).cause) ==
          FamilyFileError::kResourceLimit);
      test::Check(family.members.size() == count * stride + 1 && family.members[0].children.size() == count);
      test::Check(!family.members[0].incoming && !family.members[0].context);
      test::Check(family.members[0].objects.size() == (object == CallerObject::kPrimitive ? count : 0));
      test::Check(family.members[0].function.Children().size() ==
          family.members[0].children.size() + family.members[0].objects.size());
      if (child == ChildBody::kEmpty && object == CallerObject::kAbsent && !all_formats) {
        for (const auto& member : family.members)
          test::Check(!member.function.Phase() && !member.function.Storage());
        if (count >= 200) {
          // Two MiB fits each individual analysis through 800 siblings. The
          // former family-wide debit exhausted it even at 200 siblings.
          constexpr std::size_t child_bytes = 2U * 1024 * 1024;
          const auto independent = std::get<FileFamily>(ReadFunctionFamily(
              file, header, index, lookup, roles, sites, {0}, identity));
          test::Check(independent.members.size() == family.members.size());
          const auto& children = independent.members[0].children;
          test::Check(children.size() == count);
          for (std::uint32_t i = 0; i < count; ++i)
            test::Check(children[i].child == family.members[0].children[i].child &&
                independent.members[i + 1].function.Method() == family.members[i + 1].function.Method());
        }
      }
      for (std::uint32_t i = 0; i < count; ++i) {
        const auto& member = family.members[i * stride + 1];
        test::Check(member.function.Method() == abc::EntityOffset{kTarget} && member.context && member.incoming);
        test::Check(member.incoming->parent == FileFamily::kRoot && member.incoming->creation.offset.value == pcs[i]);
        test::Check(family.members[0].children[i].child == FunctionOwnerId{i * stride + 1});
        test::Check(member.children.size() == (writer_code ? 1U : 0U));
      }

    }
    if (child == ChildBody::kDeferredCapture) { test::Check(unlink(path) == 0); return; }
    if (count != 1 && !all_formats) { test::Check(unlink(path) == 0); return; }
    const auto conditional = ReadFunctionValues(file, header, index, {1}, identity, InputCaptureMode::kConditional);
    test::Check(std::holds_alternative<FileFunction>(conditional));
    const auto& opened_child = std::get<FileFunction>(conditional);
    test::Check(opened_child.input.Method() == abc::EntityOffset{kTarget} &&
        opened_child.values.method == opened_child.input.Method() &&
        opened_child.input.Mode() == InputCaptureMode::kConditional);
    test::Check(opened_child.input.Captures().size() == (child == ChildBody::kCapture ? 1 : 0));
    auto created = std::get<CreationTreeContext>(CreationTreeContext::Resolve(
        file, header, index, lookup, roles, sites, range.first, identity));
    if (child == ChildBody::kReceiver && !all_formats) {
      auto changed = index;
      auto& target_method = changed.methods[1];
      target_method.name = {};
      target_method.name_utf16_length = 0;
      target_method.name_offset = {anonymous_name};
      const auto resolve = [&] {
        return CreationTreeContext::Resolve(file, header, changed, lookup, roles, sites, range.first, identity);
      };
      const auto anonymous = resolve();
      test::Check(std::get<CreationTreeContext>(anonymous).Name().empty());
      for (const auto offset : {0U, anonymous_name + 2, header.file_size}) {
        target_method.name_offset = {offset};
        const auto refused = resolve();
        test::Check(std::get<CreationContextError>(std::get<CreationContextFailure>(refused).error) ==
            CreationContextError::kName);
      }
    }
    const FunctionContext context{std::move(created)};
    if (child == ChildBody::kReceiver && !all_formats) {
      auto receiver_family = std::get<FileFamily>(ReadFunctionFamily(file, header, index,
          lookup, roles, sites, {1}, identity));
      const auto result = BuildFileFamilyTrees(file, header, index, std::move(receiver_family), context);
      const auto& member = std::get<ConstructedFamily>(result).members[0];
      test::Check(member.abi && member.abi->receiver.operands == 1 &&
          member.abi->receiver.references == 1);
      test::Check(member.tree.invocation == (kind == abc::FunctionKind::kArrow ?
          InvocationForm::kReceiverMethod : InvocationForm::kDeclared));
      if (kind == abc::FunctionKind::kArrow) {
        auto forged = member.tree;
        forged.invocation = InvocationForm::kDeclared;
        test::Check(std::get<FunctionAbiError>(BuildFunctionAbi(opened_child.values.graph,
            forged, context.Frame(), context.Length())) == FunctionAbiError::kReceiver);
        if (evidence) {
          GlobalScope globals{};
          const FamilyDestination destination{Strictness::kStrict, &globals};
          const auto ready = PreparedFamily::PrepareCreated(file, header, index, lookup,
              roles, sites, range.first, identity, destination);
          test::Check(std::holds_alternative<PreparedFamily>(ready));
          test::Check(!std::holds_alternative<FamilyPrepareFailure>(
              std::get<PreparedFamily>(ready).PrintDraft(destination, *evidence)));
        }
      }
    }
    if ((child == ChildBody::kEmpty || child == ChildBody::kCell || child == ChildBody::kNestedWriter) && !all_formats) {
      auto shifted_input = std::get<FileFamily>(ReadFunctionFamily(file, header, index,
          lookup, roles, sites, {1}, identity, nullptr, &context, {},
          FamilyClassMode::kReject, nullptr, {37}));
      const auto shifted = std::get<ConstructedFamily>(BuildFileFamilyTrees(
          file, header, index, std::move(shifted_input), context));
      auto shifted_writes = std::get<FileFamily>(ReadFunctionFamily(file, header, index,
          lookup, roles, sites, {1}, identity, nullptr, &context, {},
          FamilyClassMode::kReject, nullptr, {37}));
      test::Check(shifted.root == FileFamily::kRoot);
      for (std::size_t i = 0; i < shifted.members.size(); ++i)
        test::Check(shifted.members[i].tree.owner.value == 37 + i);
      test::Check(std::holds_alternative<FamilyWrites>(VerifyFamilyWrites(index, shifted_writes, shifted)));
      if (writer_code) {
        test::Check(!shifted.members[1].tree.captures.empty());
        for (const auto& capture : shifted.members[1].tree.captures)
          test::Check(capture.target.owner == FunctionOwnerId{37});
        auto overflow = std::get<FileFamily>(ReadFunctionFamily(file, header, index,
            lookup, roles, sites, {1}, identity, nullptr, &context, {},
            FamilyClassMode::kReject, nullptr, {37}));
        overflow.first_owner = {std::numeric_limits<std::uint32_t>::max()};
        test::Check(std::get<FamilyTreeError>(std::get<FamilyTreeFailure>(
            BuildFileFamilyTrees(file, header, index, std::move(overflow), context)).cause) ==
            FamilyTreeError::kResourceLimit);
      }
      ++shifted_writes.first_owner.value;
      test::Check(std::get<FamilyWriteFailure>(VerifyFamilyWrites(index, shifted_writes, shifted)).kind ==
          FamilyWriteError::kOwner);
      auto root_family = std::get<FileFamily>(ReadFunctionFamily(file, header, index,
          lookup, roles, sites, {1}, identity));
      const auto tree_family = BuildFileFamilyTrees(file, header, index, std::move(root_family), context);
      test::Check(std::holds_alternative<ConstructedFamily>(tree_family));
      const auto& built = std::get<ConstructedFamily>(tree_family);
      auto consumed = std::get<FileFamily>(ReadFunctionFamily(file, header, index,
          lookup, roles, sites, {1}, identity, nullptr, &context));
      auto staged = std::get<FamilyTreeInput>(FamilyTreeInput::Prepare(file, header, index,
          std::move(consumed), context, nullptr, {}, &lookup, RecoveryMode::kCompleteOnly, nullptr));
      const auto retired = std::get<ConstructedFamily>(std::move(staged).Build(file, header,
          index, context, nullptr, {}, &lookup, RecoveryMode::kCompleteOnly, nullptr,
          nullptr, {}, true));
      test::Check(retired.writes && built.writes && retired.writes->stores == built.writes->stores &&
          retired.writes->captured_stores == built.writes->captured_stores &&
          retired.writes->creations == built.writes->creations);
      for (std::size_t i = 0; i < retired.members.size(); ++i) {
        const auto& closed = staged.Input().members[i].function;
        test::Check(closed.Method() == retired.members[i].tree.method &&
            closed.Identity() == retired.members[i].tree.identity);
      }
      for(const auto& member:built.members) {
        test::Check(member.flow.original!=nullptr);
        test::CheckNativeActions(member.tree,*member.flow.original);
      }
      for (const auto& member : built.members)
        test::Check(member.abi && member.sources && member.abi->parameters.size() == member.tree.parameters.size());
      const auto& root_sources = *built.members[0].sources;
      test::Check(root_sources.input_sites == opened_child.input.Input().instructions.size());
      auto missing_source = built.members[0].tree;
      test::Check(!missing_source.operations.empty()); missing_source.operations.pop_back();
      test::Check(std::get<InstructionSourceError>(BuildInstructionSources(opened_child.input,
          opened_child.values.graph, missing_source)) == InstructionSourceError::kCoverage);
      auto duplicate_source = built.members[0].tree;
      duplicate_source.operations.push_back(duplicate_source.operations.front());
      test::Check(std::get<InstructionSourceError>(BuildInstructionSources(opened_child.input,
          opened_child.values.graph, duplicate_source)) == InstructionSourceError::kPlacement);

      test::Check(std::holds_alternative<InstructionSources>(BuildInstructionSources(opened_child.input,
          opened_child.values.graph, built.members[0].tree)));
      test::Check(built.members.size() == (writer_code ? 2U : 1U) && built.root == FileFamily::kRoot &&
          built.members[0].tree.method == abc::EntityOffset{kTarget} &&
          built.members[0].tree.parameters.size() == parameters);
      test::Check(built.writes && built.writes->captured_stores == (writer_code && !deferred_writer ? 1U : 0U) &&
          built.writes->stores == (writer_code ? (deferred_writer ? 1U : 2U) : child == ChildBody::kCell ? 1U : 0U));
      auto write_inputs = std::get<FileFamily>(ReadFunctionFamily(file, header, index,
          lookup, roles, sites, {1}, identity));
      const auto stores = std::get<FamilyWrites>(VerifyFamilyWrites(index, write_inputs, built));
      if (writer_code) {
        FamilyWriteCheck premature(index, write_inputs, built.members, &lookup, nullptr);
        premature.Check(FileFamily::kRoot);
        bool rejected = false;
        try {
          premature.Close(FileFamily::kRoot);
        } catch (const FamilyWriteFailure& error) {
          rejected = error.kind == FamilyWriteError::kCoverage;
        }
        test::Check(rejected);
      }
      std::vector<FamilyWriteInput> write_views;
      for (const auto& member : write_inputs.members) {
        std::optional<FamilyWriteEdge> edge;
        if (member.incoming) edge.emplace(FamilyWriteEdge{member.incoming->parent,
            NormalWriteEdge{member.incoming->site, member.incoming->creation}});
        write_views.push_back({CaptureFunction{member.function.Normal().input, member.function.Normal().values}, edge, member.objects});
      }
      const auto viewed = std::get<FamilyWrites>(VerifyFamilyWrites(index, write_views, built));
      test::Check(viewed.facts.stores == stores.facts.stores && viewed.facts.captured_stores == stores.facts.captured_stores && viewed.facts.creations == stores.facts.creations);

      test::Check(std::holds_alternative<FamilyWrites>(VerifyFamilyWrites(index, write_inputs, built)));
      if (child != ChildBody::kEmpty) {
        auto changed = built;
        const auto& ops = write_inputs.members[0].function.Graph().ops;
        for (std::size_t op = 0; op < ops.size(); ++op)
          if (std::holds_alternative<ValueLexicalStore>(ops[op].operation)) {
            changed.members[0].flow.expressions[op].reset(); break;
          }
        test::Check(std::get<FamilyWriteFailure>(VerifyFamilyWrites(index, write_inputs, changed)).kind == FamilyWriteError::kStore);
      }
      if (writer_code) {
        auto missing = built; missing.members.pop_back();
        test::Check(std::get<FamilyWriteFailure>(VerifyFamilyWrites(index, write_inputs, missing)).kind == FamilyWriteError::kOwner);
      }
      const auto& named_tree = built.members[0].tree;
      test::Check(named_tree.inferred_name && !named_tree.self &&
          named_tree.names[named_tree.inferred_name->value] == context.Name());
      if (cell_names != CellNames::kAbsent) {
        const auto metadata = std::count_if(named_tree.symbols.begin(), named_tree.symbols.end(),
            [](const TreeSymbol& symbol) { return symbol.evidence == NameEvidence::kMetadata; });
        test::Check(metadata == (cell_names == CellNames::kSource ? 1 : 0));
        if (cell_names == CellNames::kSource) {
          test::Check(std::any_of(named_tree.symbols.begin(), named_tree.symbols.end(),
              [&](const TreeSymbol& symbol) {
                return symbol.evidence == NameEvidence::kMetadata &&
                    named_tree.names[symbol.name.value] == u"restoredValue";
              }));
          if (deferred_writer) {
            const auto& parameter = named_tree.symbols[named_tree.parameters.front().symbol.value];
            test::Check(parameter.evidence == NameEvidence::kMetadata &&
                named_tree.names[parameter.name.value] == u"restoredValue");
          } else if (writer_code) {
            const auto& writer = built.members[1].tree;
            test::Check(std::any_of(writer.names.begin(), writer.names.end(),
                [](const std::u16string& name) { return name == u"restoredValue"; }));
          }
        }
      }
      std::ostringstream named_output;
      test::Check(std::holds_alternative<PrintedFamilyDraft>(PrintFamilyDraft(built, named_output)));
      test::Check(named_output.str().starts_with("({["));
      auto prepared_result = PreparedFamily::PrepareCreated(file, header, index, lookup,
          roles, sites, range.first, identity, {});
      test::Check(std::holds_alternative<PreparedFamily>(prepared_result));
      auto prepared = std::get<PreparedFamily>(std::move(prepared_result));
      test::Check(prepared.Family().members.size() == built.members.size() && prepared.Identity() == identity);
      for (std::size_t i = 0; i < built.members.size(); ++i) {
        const auto receipt = prepared.Receipt({static_cast<std::uint32_t>(i)});
        test::Check(!ValidateRouteReceipt(receipt) && receipt.stage == SourceStage::kTreeVerified &&
            receipt.coverage == Coverage::kIncomplete && receipt.route == abcd::source::SourceRoute::kValueTree &&
            receipt.method == built.members[i].tree.method && receipt.record == built.members[i].record &&
            receipt.work_revision == built.members[i].tree.value_revision.value);
      }
      std::ostringstream prepared_output;
      test::Check(std::holds_alternative<PrintedFamilyDraft>(prepared.PrintDraft(
          {Strictness::kStrict, nullptr}, prepared_output)));
      test::Check(prepared_output.str() == named_output.str());
      std::ostringstream refused_output;
      const auto refused = prepared.PrintDraft({Strictness::kSloppy, nullptr}, refused_output);
      test::Check(std::get<FamilyPrepareError>(std::get<FamilyPrepareFailure>(refused).cause) ==
          FamilyPrepareError::kStrictness && refused_output.str().empty());

      if (child == ChildBody::kEmpty && parameters == 0) {
        const auto fresh = [&] {
          return std::get<PreparedFamily>(PreparedFamily::PrepareCreated(file, header, index,
              lookup, roles, sites, range.first, identity, {}));
        };
        std::ostringstream failed_output;
        const auto overflow = FamilyEmission::Write(fresh(), {Strictness::kStrict, nullptr},
            failed_output, {std::numeric_limits<std::size_t>::max()});
        test::Check(std::get<TreePrintFailure>(std::get<FamilyEmitFailure>(overflow)) == TreePrintError::kOutputLimit);
        test::Check(failed_output.str().empty());
      }
      if (deferred_writer && evidence) *evidence << prepared_output.str();
      retained_source = prepared_output.str();
      retained_family.emplace(std::move(prepared));
      const auto mismatch = BuildFunctionAbi(opened_child.values.graph, built.members[0].tree,
          context.Frame(), static_cast<std::uint32_t>(parameters) + 1);
      test::Check(std::get<FunctionAbiError>(mismatch) == FunctionAbiError::kLength);
    }
    constexpr FunctionOwnerId kSyntaxOwner{99};
    const auto resolve = [&]() {
      return ResolveFunctionSyntax(file, header, index, context, opened_child.body,
          opened_child.values.graph, kSyntaxOwner);
    };
    const auto syntax = std::get<ResolvedSyntax>(resolve());
    test::Check(syntax.syntax.owner == kSyntaxOwner && syntax.syntax.method == context.Target() &&
        syntax.syntax.identity == identity && syntax.syntax.callable == context.Callable() &&
        syntax.syntax.strictness == context.Mode() && syntax.syntax.parameters.size() == parameters);
    if (cell_names != CellNames::kAbsent)
      test::Check(syntax.syntax.locals.size() == (cell_names == CellNames::kReserved ? 0U : 1U));
    test::Check(syntax.syntax.inferred_name &&
        syntax.syntax.names[syntax.syntax.inferred_name->value] == context.Name());
    test::Check(syntax.operations.size() == opened_child.values.graph.ops.size() &&
        syntax.value_revision == opened_child.values.graph.revision &&
        syntax.cfg_revision == opened_child.values.graph.cfg_revision &&
        syntax.View().name_count == syntax.syntax.names.size() &&
        syntax.View().text_count == syntax.syntax.texts.size());
    for (const auto& parameter : syntax.syntax.parameters)
      test::Check(!parameter.name && parameter.evidence == NameEvidence::kSynthesized);
    auto wrong_index = index; ++wrong_index.methods[context.Position().value].offset.value;
    test::Check(std::get<SyntaxResolutionError>(std::get<SyntaxResolutionFailure>(ResolveFunctionSyntax(
        file, header, wrong_index, context, opened_child.body, opened_child.values.graph, kSyntaxOwner))) == SyntaxResolutionError::kContext);
    if (child == ChildBody::kCapture)
      test::Check(std::holds_alternative<FunctionFileFailure>(ReadFunctionValues(file, header,
          index, {1}, identity, InputCaptureMode::kClosed)));
    auto stale = identity; ++stale.file_size;
    test::Check(std::get<FunctionFileError>(std::get<FunctionFileFailure>(ReadFunctionValues(file,
        header, index, {1}, stale, InputCaptureMode::kConditional))) == FunctionFileError::kIdentity);

    auto prepared = VerifiedFunction::PrepareCreated(file, header, index, lookup, roles, sites, range.first, identity);
    const bool refuses = child == ChildBody::kCapture || child == ChildBody::kRecursive || child == ChildBody::kNestedWriter;
    test::Check(std::holds_alternative<FunctionPrepareFailure>(prepared) == refuses);
    if (!refuses) {
      const auto& function = std::get<VerifiedFunction>(prepared);
      test::Check(!function.ClassCreation() && function.FunctionCreation() &&
          function.FunctionCreation()->pc.value == pcs.front() &&
          function.Receipt().stage == SourceStage::kTreeVerified);
      test::Check(function.Tree().callable == (kind == abc::FunctionKind::kArrow ? CallableKind::kArrow : CallableKind::kFunction));
      if (child == ChildBody::kCell) {
        test::Check(std::any_of(function.Tree().symbols.begin(), function.Tree().symbols.end(),
            [](const auto& symbol) { return symbol.kind == BindingKind::kLocal; }));
      }
      std::ostringstream output;
      test::Check(std::get<TreePrintFailure>(PrintFunctionTree(function, output)) == TreePrintError::kUnsupportedContext);
      test::Check(output.str().empty());
    }
    if (all_formats) {
      test::Check(std::get<FunctionPrepareFailure>(VerifiedFunction::PrepareCreated(
          file, header, index, lookup, roles, sites, {range.first.value + 2}, identity)).kind == FunctionPrepareError::kContext);
    }
  }
  if (retained_family) {
    std::get<std::unique_ptr<corpus::AbcFile>>(opened).reset();
    std::ostringstream detached_output;
    test::Check(std::holds_alternative<PrintedFamilyDraft>(retained_family->PrintDraft(
        {Strictness::kStrict, nullptr}, detached_output)));
    test::Check(detached_output.str() == retained_source);
    std::ostringstream published;
    constexpr GeneratedOffset kDestination{37};
    auto emitted = FamilyEmission::Write(std::move(*retained_family),
        {Strictness::kStrict, nullptr}, published, kDestination);
    test::Check(std::holds_alternative<FamilyEmission>(emitted));
    const auto& emission = std::get<FamilyEmission>(emitted);
    test::Check(published.str() == retained_source && emission.Destination().begin == kDestination.byte &&
        emission.Destination().end == kDestination.byte + retained_source.size());
    test::Check(emission.Receipts().size() == emission.Family().Family().members.size());
    for (std::size_t i = 0; i < emission.Receipts().size(); ++i) {
      const auto& receipt = emission.Receipts()[i];
      test::Check(!ValidateRouteReceipt(receipt) && receipt.stage == SourceStage::kPrinted &&
          receipt.coverage == Coverage::kComplete && receipt.route == abcd::source::SourceRoute::kValueTree);
      test::Check(emission.Positions().members[i].fragment == FunctionFragment::kFunctionExpression);
    }
  }
  test::Check(unlink(path) == 0);
}
}  // namespace
int main(int argc, char** argv) {
  if (argc == 2 && std::string_view(argv[1]) == "--deferred-source") {
    Run(1, abc::FunctionKind::kBaseConstructor, ChildBody::kNestedWriter, false, 1,
        CallerObject::kAbsent, SnapshotCase::kRead, &std::cout, true);
    return 0;
  }
  if (argc == 2 && (std::string_view(argv[1]) == "--named-deferred-source" ||
      std::string_view(argv[1]) == "--named-deferred-arrow-source")) {
    Run(1, std::string_view(argv[1]) == "--named-deferred-source" ? abc::FunctionKind::kBaseConstructor :
        abc::FunctionKind::kArrow, ChildBody::kNestedWriter, false, 1,
        CallerObject::kAbsent, SnapshotCase::kRead, &std::cout, true, CellNames::kSource);
    return 0;
  }
  if (argc == 2 && std::string_view(argv[1]) == "--receiver-source") {
    Run(1, abc::FunctionKind::kArrow, ChildBody::kReceiver, false, 0,
        CallerObject::kAbsent, SnapshotCase::kRead, &std::cout);
    return 0;
  }
  if (argc == 2 && std::string_view(argv[1]) == "--snapshot-json") {
    Run(2, abc::FunctionKind::kArrow, ChildBody::kSnapshot, false, 1,
        CallerObject::kAbsent, SnapshotCase::kReceiver, &std::cout);
    for (const auto parameters : {0U, 1U, 2U, 200U, 201U}) {
      for (const auto variant : {SnapshotCase::kRead, SnapshotCase::kWrite, SnapshotCase::kPair, SnapshotCase::kBranch, SnapshotCase::kLoop, SnapshotCase::kSelf}) {
        if (parameters == 0 && variant != SnapshotCase::kRead) continue;
        if (parameters < 2 && variant == SnapshotCase::kLoop) continue;
        Run(2, abc::FunctionKind::kBaseConstructor, ChildBody::kSnapshot, false,
            static_cast<std::uint8_t>(parameters), CallerObject::kAbsent, variant, &std::cout);
        Run(2, abc::FunctionKind::kArrow, ChildBody::kSnapshot, false,
            static_cast<std::uint8_t>(parameters), CallerObject::kAbsent, variant, &std::cout);
      }
    }
    return 0;
  }
  test::Check(argc == 1);
  for (auto kind : {abc::FunctionKind::kBaseConstructor, abc::FunctionKind::kArrow}) {
    Run(1, kind, ChildBody::kDispatch, false, 1);
    Run(1, kind, ChildBody::kLiveReload, false, 1);
  }
  Run(2, abc::FunctionKind::kArrow, ChildBody::kSnapshot, false, 1,
      CallerObject::kAbsent, SnapshotCase::kReceiver);
  for (const auto kind : {abc::FunctionKind::kBaseConstructor, abc::FunctionKind::kArrow})
    for (const auto parameters : {0U, 1U, 200U, 201U})
      Run(2, kind, ChildBody::kSnapshot, false, static_cast<std::uint8_t>(parameters));
  for (const auto count : {0U, 1U, 2U, 200U, 201U, 400U, 800U}) Run(count, abc::FunctionKind::kBaseConstructor, ChildBody::kEmpty);
  for (const auto count : {1U, 2U, 200U, 201U})
    Run(count, abc::FunctionKind::kArrow, ChildBody::kDeferredCapture);
  Run(4, abc::FunctionKind::kBaseConstructor, ChildBody::kEmpty, true);
  for (const auto kind : {abc::FunctionKind::kBaseConstructor, abc::FunctionKind::kArrow})
    for (const auto child : {ChildBody::kEmpty, ChildBody::kReceiver, ChildBody::kCapture, ChildBody::kCell}) Run(1, kind, child);
  for (const auto count : {1U, 2U, 200U, 201U})
    Run(1, abc::FunctionKind::kBaseConstructor, ChildBody::kEmpty, false, static_cast<std::uint8_t>(count));
  for (const auto kind : {abc::FunctionKind::kBaseConstructor, abc::FunctionKind::kArrow})
    for (const auto child : {ChildBody::kCell, ChildBody::kNestedWriter})
      for (const auto names : {CellNames::kSource, CellNames::kCollision, CellNames::kReserved})
        Run(1, kind, child, false, 0, CallerObject::kAbsent, SnapshotCase::kRead, nullptr, false, names);
  Run(1, abc::FunctionKind::kBaseConstructor, ChildBody::kRecursive);
  Run(1, abc::FunctionKind::kBaseConstructor, ChildBody::kNestedWriter);
  Run(1, abc::FunctionKind::kBaseConstructor, ChildBody::kNestedWriter, false, 1,
      CallerObject::kAbsent, SnapshotCase::kRead, nullptr, true);
  for (const auto kind : {abc::FunctionKind::kBaseConstructor, abc::FunctionKind::kArrow})
    Run(1, kind, ChildBody::kNestedWriter, false, 1,
        CallerObject::kAbsent, SnapshotCase::kRead, nullptr, true, CellNames::kSource);
  for (const auto count : {0U, 1U, 2U, 200U, 201U})
    Run(count, abc::FunctionKind::kBaseConstructor, ChildBody::kEmpty, false, 0, CallerObject::kPrimitive);
  Run(1, abc::FunctionKind::kBaseConstructor, ChildBody::kEmpty, false, 0, CallerObject::kMethod);
}

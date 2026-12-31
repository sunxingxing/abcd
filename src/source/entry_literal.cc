// Copyright 2027 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "entry_literal.h"

#include <set>

#include "../analysis/skipped_branches.h"
#include "abcd/abc/control_transfer.h"
#include "abcd/abc/method_lookup.h"
#include "abcd/abc/method_target.h"
#include "abcd/abc/pool_reference.h"
#include "abcd/abc/record_attributes.h"
#include "abcd/abc/string_entity.h"
#include "abcd/analysis/exception_dispatch.h"
#include "abcd/source/capture_preservation.h"
#include "class_creator.h"
#include "frame_entry.h"
#include "function_context.h"
#include "function_file.h"

namespace abcd::source {
namespace {
// In a method that never pops its environment, a depth-zero write after
// any successful push cannot name the cell captured by the class. Include
// exceptional paths before the first push and the writes of nested closures.
bool LocalWrites(const abc::MethodBody& body, const abc::FrameLayout& frame,
                 const MethodConstants& constants,
                 const abc::MethodLookup& lookup) {
  using namespace analysis;
  const auto& code = body.instructions;
  if (code.empty()) return false;
  const auto summary = ProveCapturePreservation(body, constants, &lookup,
                                                CaptureDetail::kWrites);
  const auto* proof = std::get_if<CapturePreservations>(&summary);
  if (!proof) return false;
  std::vector<bool> writes(code.size()), push(code.size());
  std::size_t cursor = 0;
  for (size_t i = 0; i < code.size(); ++i) {
    const auto& op = code[i].decoded;
    auto lexical = LiftLexicalInstruction(op, frame.registers);
    if (auto* store = std::get_if<LexicalStore>(&lexical)) {
      if (store->address.depth.value) return false;
      writes[i] = true;
    } else if (std::holds_alternative<PushEnvironment>(lexical))
      push[i] = true;
    else if (auto* error = std::get_if<LexicalError>(&lexical)) {
      if (*error != LexicalError::kUnsupportedOpcode) return false;
    } else if (!std::holds_alternative<LexicalLoad>(lexical))
      return false;
    if (std::holds_alternative<CreatePrivateNames>(
            LiftPrivateProperty(op, frame.registers)))
      return false;
    if (!std::holds_alternative<FunctionCreation>(LiftFunctionCreation(op)) &&
        !std::holds_alternative<ClassCreation>(LiftClassCreation(op)) &&
        !std::holds_alternative<BufferedObjectCreation>(
            LiftObjectCreation(op)) &&
        !std::holds_alternative<BufferedArrayCreation>(LiftArrayCreation(op)))
      continue;
    if (cursor >= proof->sites.size() ||
        proof->sites[cursor].pc != code[i].offset)
      return false;
    for (auto cell : proof->sites[cursor++].writes) {
      if (cell.depth.value) return false;
      writes[i] = true;
    }
  }
  if (cursor != proof->sites.size()) return false;
  if (std::ranges::find(writes, true) == writes.end()) return true;
  if (auto path = TraceRepeatedFrame(body, frame)) {
    // Between the prefix and allocation TraceEntry admits only scalar
    // operations and control flow, hence no closure can capture the entry.
    for (size_t i = 0; i <= path->prefix_end; ++i)
      if (writes[i]) return false;
    return true;
  }
  auto dispatch = BuildExceptionDispatch(body, constants.header.profile);
  const auto* routes = std::get_if<ExceptionDispatch>(&dispatch);
  if (!routes) return false;
  std::vector<bool> seen(code.size());
  std::vector<size_t> pending{0};
  auto edge = [&](abc::CodeOffset pc) {
    auto pos =
        std::ranges::lower_bound(code, pc, {}, &abc::BodyInstruction::offset);
    if (pos == code.end() || pos->offset != pc) return false;
    pending.push_back(pos - code.begin());
    return true;
  };
  using T = abc::ControlTransfer;
  while (!pending.empty()) {
    auto i = pending.back();
    pending.pop_back();
    if (i >= code.size() || writes[i]) return false;
    if (seen[i]) continue;
    seen[i] = true;
    const auto& insn = code[i];
    if (auto route = routes->Find(insn.offset);
        route && !edge(route->handler_pc))
      return false;
    if (push[i]) continue;
    auto transfer = abc::GetControlTransfer(insn.decoded.opcode);
    if (!transfer || *transfer == T::kSuspend) return false;
    if (*transfer == T::kBranch || *transfer == T::kJump)
      if (!insn.branch_target || !edge(*insn.branch_target)) return false;
    if (*transfer == T::kBranch || *transfer == T::kFallthrough)
      pending.push_back(i + 1);
  }
  return true;
}

bool ClosedClass(const MethodConstants& entry, const abc::MethodLookup& lookup,
                 const FunctionContext& owner, abc::CodeOffset pc,
                 const analysis::ClassCreation& creation,
                 const abc::MethodBody& body) {
  const auto& file = entry.file;
  const auto& header = entry.header;
  const auto& index = entry.index;
  // Only this class may receive the entry frame. Other buffered literals
  // require their own complete read-only certificate.
  const auto summary =
      ProveCapturePreservation(body, entry, &lookup, CaptureDetail::kWrites);
  const auto* proof = std::get_if<CapturePreservations>(&summary);
  if (!proof) return false;
  for (const auto& site : body.instructions) {
    if (site.offset == pc) continue;
    const auto& op = site.decoded;
    using namespace analysis;
    if (std::holds_alternative<CreatePrivateNames>(LiftPrivateProperty(op, 0)))
      return false;
    if (!std::holds_alternative<FunctionCreation>(LiftFunctionCreation(op)) &&
        !std::holds_alternative<ClassCreation>(LiftClassCreation(op)) &&
        !std::holds_alternative<BufferedObjectCreation>(
            LiftObjectCreation(op)) &&
        !std::holds_alternative<BufferedArrayCreation>(LiftArrayCreation(op)))
      continue;
    const auto pos = std::ranges::lower_bound(proof->sites, site.offset, {},
                                              &CapturePreservation::pc);
    if (pos == proof->sites.end() || pos->pc != site.offset ||
        !pos->writes.empty())
      return false;
  }
  auto resolved = abc::ResolveMethodTarget(
      file, header, index, lookup, entry.method, creation.constructor);
  const auto* ctor = std::get_if<abc::MethodTarget>(&resolved);
  if (!ctor || ctor->attributes.sendable ||
      (owner.ConstructorSite() && ctor->position != owner.Position())) return false;
  auto reference = abc::ResolvePoolReference(
      file, header, index, entry.method, creation.literal,
      abc::PoolEntityKind::kLiteralArray);
  auto* ref = std::get_if<abc::PoolReference>(&reference);
  if (!ref || (owner.ClassSite() && ref->offset != owner.ClassSite()->literal)) return false;
  auto literal = abc::ReadLiteralArray(file, header, ref->offset);
  const auto* array = std::get_if<abc::LiteralArray>(&literal);
  if (!array) return false;
  auto parsed = abc::DecodeClassBuffer(*array);
  auto* buffer = std::get_if<abc::ClassBuffer>(&parsed);
  if (!buffer) return false;
  std::set<abc::MethodPosition> targets{ctor->position};
  for (auto& p : buffer->properties)
    if (auto* fn = std::get_if<abc::ClassMethod>(&p.value)) {
      auto position = lookup.Find(fn->target);
      if (!position) return false;
      targets.insert(*position);
    }
  for (auto position : targets) {
    auto& method = index.methods.at(position.value);
    if (!method.code) return false;
    auto decoded = abc::DecodeMethodBody(file, header.profile, *method.code);
    auto* raw = std::get_if<abc::MethodBody>(&decoded);
    auto type = abc::ReadCallType(file, header, index, method.annotations);
    auto* flags = std::get_if<abc::CallType>(&type);
    if (!raw || !flags) return false;
    auto layout =
        abc::BuildFrameLayout(method.code->registers, method.code->arguments,
                              abc::DecodeCallFlags(flags->value));
    auto* frame = std::get_if<abc::FrameLayout>(&layout);
    if (!frame ||
        !LocalWrites(*raw, *frame,
                     MethodConstants{file, header, index, method.offset},
                     lookup))
      return false;
  }
  return true;
}

bool SameInstruction(const abc::BodyInstruction& a,
                     const abc::BodyInstruction& b) {
  const auto& x = a.decoded;
  const auto& y = b.decoded;
  if (a.offset != b.offset || a.branch_target != b.branch_target ||
      x.opcode != y.opcode || x.size != y.size ||
      x.operand_count != y.operand_count || x.branch_delta != y.branch_delta)
    return false;
  for (std::size_t k = 0; k < x.operand_count; ++k)
    if (x.operands[k].raw_bits != y.operands[k].raw_bits) return false;
  return true;
}
}  // namespace

std::optional<std::u16string> ReadEntryLiteral(const corpus::AbcFile& file,
                                               const abc::Header& header,
                                               const abc::MetadataIndex& index,
                                               const abc::MethodLookup& lookup,
                                               ClassCreator creator,
                                               const FunctionContext& owner) {
  const auto* entry = creator.Normal();
  const auto* member = owner.ClassSite();
  const auto* constructor = owner.ConstructorSite();
  const auto& identity = owner.Identity();
  if (!entry ||
      identity.contract != SourceContract::kLanguageSourceV10 ||
      identity != creator.Identity() || identity.profile != header.profile ||
      identity.abc_version != header.version ||
      identity.file_size != file.Size() ||
      owner.Concurrent() ||
      owner.ModuleDomain() != analysis::ModuleDomain::kOrdinary ||
      owner.Position().value >= index.methods.size())
    return {};
  // A derived constructor belongs to the class creation itself. It has
  // no member literal entry, so check its exact pool target in ClosedClass.
  if (constructor) {
    if (owner.Callable() != CallableKind::kDerivedConstructor ||
        constructor->original_pc || constructor->creator != creator.Method() ||
        constructor->target != owner.Target() || owner.ClassContext()->InstanceInitializer())
      return {};
  } else if (!member || owner.Callable() != CallableKind::kMethod ||
             member->kind != abc::ClassMethodKind::kOrdinary ||
             member->creator != creator.Method() || member->target != owner.Target())
    return {};
  const auto& creation = constructor ? constructor->creation : member->creation;
  const auto pc = constructor ? constructor->pc : member->pc;
  if (creation.kind != abc::ClassKind::kOrdinary) return {};
  const auto& target = index.methods[owner.Position().value];
  if (target.offset != owner.Target() ||
      target.owner_offset != creator.Record())
    return {};
  const auto site = creator.Site(owner);
  const auto& sites = creator.Graph().input.sites;
  if (!site || site->value >= sites.size() || !sites[site->value] ||
      !entry->input.IsCreatorOf(owner, creator.Record(), *site))
    return {};
  const auto frames = creator.EntryFramesAt(*sites[site->value]);
  if (frames.value != 1 ||
      frames.coverage != analysis::EntryFrameCoverage::kModuleChain)
    return {};
  const auto position = lookup.Find(creator.Method());
  if (!position || position->value >= index.methods.size()) return {};
  const auto& method = index.methods[position->value];
  if (method.offset != creator.Method() ||
      method.name != abc::kDefaultEntryMethod || !method.code ||
      method.code->try_count || method.owner_offset != creator.Record() ||
      entry->frame.parameters || !entry->body.tries.empty() ||
      !entry->body.handlers.empty())
    return {};

  // Replay the entry projection only on demand. The working graph alone
  // sees the allocation hoisted ahead of dispatch and cannot certify that
  // every original frame was initialized before the class captured it.
  auto decoded = abc::DecodeMethodBody(file, header.profile, *method.code);
  auto* body = std::get_if<abc::MethodBody>(&decoded);
  if (!body) return {};
  if (!ClosedClass(MethodConstants{file, header, index, method.offset}, lookup,
                   owner, pc, creation, *body))
    return {};
  analysis::ProjectSkippedBranches(*body, entry->frame.locals,
                                   entry->frame.registers);
  const auto allocation =
      ProjectInvariantFrame(*body, entry->frame.locals, entry->frame.registers);
  if (!allocation ||
      body->instructions.size() != entry->body.instructions.size() ||
      site->value >= body->instructions.size() ||
      body->instructions[site->value].offset != pc)
    return {};

  // ProjectInvariantFrame proved the initial dispatch, the single store
  // from the accumulator to (0,0), and no side entrance between allocation
  // and store. The final LDA_STR in that interval supplies every generation.
  std::optional<abc::PoolIndex> literal;
  bool initialized = false;
  for (std::size_t i = 0; i < body->instructions.size(); ++i) {
    const auto& original = body->instructions[i];
    if (!SameInstruction(original, entry->body.instructions[i])) return {};
    if (original.offset <= *allocation || initialized) continue;
    if (original.offset >= pc) return {};
    const auto& op = original.decoded;
    if (op.opcode == abc::Opcode::kNOP) continue;
    if (op.opcode == abc::Opcode::kLDA_STR_ID16) {
      literal =
          abc::PoolIndex{static_cast<std::uint32_t>(op.operands[0].raw_bits)};
      continue;
    }
    if (!literal) return {};
    initialized = true;
  }
  if (!initialized || !literal) return {};
  auto reference =
      abc::ResolvePoolReference(file, header, index, creator.Method(), *literal,
                                abc::PoolEntityKind::kString);
  const auto* ref = std::get_if<abc::PoolReference>(&reference);
  if (!ref) return {};
  auto text = abc::ReadStringEntity(file, header, ref->offset);
  if (auto* seed = std::get_if<std::u16string>(&text);
      seed && !file.CheckReadConsistency())
    return std::move(*seed);
  return {};
}
}  // namespace abcd::source

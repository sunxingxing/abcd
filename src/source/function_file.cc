// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "function_file.h"
#include "abcd/analysis/transparent_rethrow.h"

#include <algorithm>
#include <bit>
#include <new>
#include <stdexcept>
#include <tuple>
#include "abcd/abc/call_type.h"
#include "abcd/abc/method_attributes.h"
#include "abcd/source/method_context.h"
#include "class_creator.h"
#include "class_prototype.h"
#include "recovery_scratch.h"
#include "tree_checks.h"

namespace abcd::source {
struct FunctionInputAccess {
  static std::variant<FunctionInput, FunctionInputFailure> BuildEntry(
      RouteInputIdentity identity, const abc::MethodInfo& method,
      const abc::MethodBody& body, const abc::FrameLayout& frame, InputCaptureMode mode,
      analysis::SemanticBudget budget, std::span<const analysis::PrivateInstallationSite> installations,
      analysis::ModuleReadPolicy module_reads) {
    return FunctionInput::BuildInput(identity, method.offset, method.owner_offset, body, frame, mode,
        budget, nullptr, nullptr, analysis::GlobalReadValues::kUnknown, nullptr, {}, installations,
        module_reads, ModuleStorage::kUnproved);
  }
};
struct ClassPrivateInstallationAccess {
  static void SetWindow(ClassPrivateInstallation& installation, analysis::PrivateNameWindow window) {
    installation.window_ = window;
  }
};

struct PrivateClassSignatureAccess {
  static PrivateClassSignature Seal(RouteInputIdentity identity, abc::EntityOffset creator, abc::EntityOffset target,
      abc::CodeOffset class_site, analysis::ClassCreation creation, abc::MethodPosition position,
      const abc::FrameLayout& frame, PrivateConstructorInitialization initializer) {
    PrivateClassSignature result;
    result.identity_ = identity;
    result.creator_ = creator;
    result.target_ = target;
    result.class_site_ = class_site;
    result.constructor_ = position;
    result.creation_ = creation;
    result.frame_ = frame;
    result.initializer_ = initializer;
    return result;
  }
};
namespace {
std::optional<analysis::PrivateNameWindow> ReadPrivateNameWindow(const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, abc::EntityOffset method,
    const PrivateNamePreparation& site, analysis::SemanticBudget budget) {
  const auto reference = abc::ResolvePoolReference(file,header,index,method,
      site.creation.methods,abc::PoolEntityKind::kLiteralArray);
  const auto* pool = std::get_if<abc::PoolReference>(&reference);
  if (!pool) return {};
  const auto literal = abc::ReadLiteralArray(file,header,pool->offset,{budget.bytes});
  const auto* array = std::get_if<abc::LiteralArray>(&literal);
  if (!array || array->entries.size() > budget.work ||
      array->entries.capacity() > budget.bytes / sizeof(abc::LiteralEntry)) return {};
  budget.bytes -= array->entries.capacity() * sizeof(abc::LiteralEntry);
  budget.work -= array->entries.size();
  if (site.direct_domains.size() > budget.work) return {};
  const auto layout = abc::DecodePrivateClassBuffer(*array,{budget.bytes});
  const auto* buffer = std::get_if<abc::PrivateClassBuffer>(&layout);
  if (!buffer) return {};
  const auto proof = analysis::ProvePrivateNameWindow(site.creation,*buffer,site.allocation,site.direct_domains);
  const auto* window = std::get_if<analysis::PrivateNameWindow>(&proof);
  return window ? std::optional{*window} : std::nullopt;
}

struct PrivateMethodBody {
  abc::MethodBody body;
  abc::FrameLayout frame;
  abc::FunctionKind kind;
  analysis::SemanticBudget remaining;
  abc::MethodPosition position;
};
struct PrivateMethodFrame {
  abc::FrameLayout frame;
  abc::FunctionKind kind;
};

std::optional<abc::MethodPosition> ResolvePrivateMethod(const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup, const abc::MethodInfo& creator,
    abc::PoolIndex method_operand) {
  const auto reference = abc::ResolvePoolReference(file, header, index, creator.offset, method_operand,
      abc::PoolEntityKind::kMethod);
  const auto* target = std::get_if<abc::PoolReference>(&reference);
  const auto position = target ? lookup.Find(target->offset) : std::nullopt;
  if (!position || position->value >= index.methods.size()) return {};
  const auto& method = index.methods[position->value];
  if (!method.code || method.owner_offset != creator.owner_offset) return {};
  return position;
}

std::optional<PrivateMethodFrame> ReadPrivateMethodFrame(const corpus::AbcFile& file,
    const abc::Header& header, const abc::MetadataIndex& index,
    const abc::MethodInfo& method, analysis::SemanticBudget budget) {
  const auto attributes = abc::DecodeMethodAttributes(method.access_flags, header.profile);
  const auto* flags = std::get_if<abc::MethodAttributes>(&attributes);
  if (!flags || flags->sendable) return {};
  const auto call = abc::ReadCallType(file, header, index, method.annotations, {budget.bytes});
  const auto* type = std::get_if<abc::CallType>(&call);
  if (!type) return {};
  const auto framed = abc::BuildFrameLayout(method.code->registers, method.code->arguments,
      abc::DecodeCallFlags(type->value));
  const auto* frame = std::get_if<abc::FrameLayout>(&framed);
  if (!frame || !frame->this_value) return {};
  return PrivateMethodFrame{*frame, flags->kind};
}

std::optional<PrivateMethodBody> ReadPrivateMethodBody(const corpus::AbcFile& file,
    const abc::Header& header, const abc::MetadataIndex& index,
    abc::MethodPosition position, analysis::SemanticBudget budget) {
  const auto& method = index.methods[position.value];
  const auto frame = ReadPrivateMethodFrame(file, header, index, method, budget);
  if (!frame) return {};
  auto decoded = abc::DecodeMethodBody(file, header.profile, *method.code, {budget.bytes});
  auto* body = std::get_if<abc::MethodBody>(&decoded);
  if (!body) return {};
  try {
    TreeCheckBudget checked(budget);
    checked.Admit(body->instructions.capacity(), sizeof(abc::BodyInstruction));
    checked.Admit(body->tries.capacity(), sizeof(abc::TryRegion));
    checked.Admit(body->handlers.capacity(), sizeof(abc::CatchHandler));
    return PrivateMethodBody{std::move(*body), frame->frame, frame->kind, checked.Remaining(), position};
  } catch (const TreeStructureError&) {
    // Failure to retain optional field evidence cannot invalidate the prefix.
    return {};
  }
}

std::optional<PrivateFieldInitialization> ReadPrivateFieldInitialization(const corpus::AbcFile& file,
    const abc::Header& header, const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    const abc::MethodInfo& creator, const RetainedPrivateClassMember& member,
    const analysis::PrivateNameWindow& window, analysis::SemanticBudget budget) {
  if (!window.fields) return {};
  const auto target = ResolvePrivateMethod(file, header, index, lookup, creator, member.method);
  if (!target) return {};
  const auto method = ReadPrivateMethodBody(file, header, index, *target, budget);
  if (!method) return {};
  auto proven = ProvePrivateFieldInitialization(method->body, header.profile, method->frame,
      window, member.class_depth, method->remaining);
  if (auto* fields = std::get_if<PrivateFieldInitialization>(&proven)) return std::move(*fields);
  return {};
}

enum class PrivateConstructorRead { kFragment, kCompleteClass };
struct PrivateInitializerCall {
  abc::CodeOffset pc;
  std::optional<PrivateClassSignature> signature;
};

std::optional<PrivateInitializerCall> ReadPrivateInitializerCall(const corpus::AbcFile& file,
    const abc::Header& header, const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    const abc::MethodInfo& creator, const PrivateNamePreparation& site, RouteInputIdentity identity,
    analysis::SemanticBudget budget, PrivateConstructorRead read = PrivateConstructorRead::kFragment,
    std::span<const CapturedBaseInitializer> captured = {}) {
  if (!site.base_class || !site.retained_member) return {};
  const auto target = ResolvePrivateMethod(file, header, index, lookup, creator, site.base_class->constructor);
  if (!target) return {};
  if (!captured.empty() && read == PrivateConstructorRead::kCompleteClass) {
    const auto proof = std::ranges::lower_bound(captured, *target, {}, &CapturedBaseInitializer::constructor);
    if (proof != captured.end() && proof->constructor == *target) {
      if (proof->call.slot != site.retained_member->slot) return {};
      return PrivateInitializerCall{proof->call.pc, PrivateClassSignatureAccess::Seal(identity, creator.offset,
          index.methods[target->value].offset, site.class_site, *site.base_class, *target, proof->frame, proof->call)};
    }
  }
  const auto method = ReadPrivateMethodBody(file, header, index, *target, budget);
  if (!method || (method->kind != abc::FunctionKind::kBaseConstructor && method->kind != abc::FunctionKind::kNone))
    return {};
  const bool complete = read == PrivateConstructorRead::kCompleteClass;
  const auto prefix = complete && kSourceResourceFailures == ResourceFailureScope::kExcluded
      ? BaseInitializationPrefix::kUnobservedReceiver : BaseInitializationPrefix::kInert;
  const auto matched = ProveBaseInstanceInitialization(method->body, method->frame,
      site.retained_member->slot, method->remaining, header.profile, prefix);
  const auto* call = std::get_if<BaseInitializationCall>(&matched);
  if (!call) return {};
  PrivateInitializerCall result{call->pc, {}};
  if (complete || method->frame.parameters == site.base_class->length)
    result.signature = PrivateClassSignatureAccess::Seal(identity, creator.offset,
        index.methods[method->position.value].offset, site.class_site, *site.base_class,
        method->position, method->frame, *call);
  return result;
}

std::optional<PrivateClassSignature> ReadPrivateClassSignature(const corpus::AbcFile& file,
    const abc::Header& header, const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    const abc::MethodInfo& creator, const abc::FrameLayout& creator_frame, const CleanupBody& cleanup,
    const PrivateNamePreparation& site, RouteInputIdentity identity, TreeCheckBudget& checked,
    std::span<const CapturedBaseInitializer> captured = {}) {
  if (site.base_class) {
    auto proved = ReadPrivateInitializerCall(file, header, index, lookup, creator, site, identity,
        checked.Remaining(), PrivateConstructorRead::kCompleteClass, captured);
    return proved ? std::move(proved->signature) : std::nullopt;
  }
  if (!site.retained_member) return {};
  const auto& code = cleanup.Original().instructions;
  const auto work = std::bit_width(code.size()) + 1;
  if (work > checked.Remaining().work) return {};
  checked.Step(work);
  const auto at = std::ranges::lower_bound(code, site.class_site, {}, &abc::BodyInstruction::offset);
  if (at == code.end() || at->offset != site.class_site) return {};
  const auto lifted = analysis::LiftSemanticInstruction(*at, header.profile, creator_frame.registers, &creator_frame);
  const auto* operation = std::get_if<analysis::SemanticInstruction>(&lifted);
  const auto* creation = operation ? std::get_if<analysis::ClassCreation>(&operation->operation) : nullptr;
  if (!creation || creation->kind != abc::ClassKind::kOrdinary) return {};
  const auto target = ResolvePrivateMethod(file, header, index, lookup, creator, creation->constructor);
  if (!target) return {};
  const auto& method = index.methods[target->value];
  const auto frame = ReadPrivateMethodFrame(file, header, index, method, checked.Remaining());
  if (!frame || (frame->kind != abc::FunctionKind::kBaseConstructor && frame->kind != abc::FunctionKind::kNone) ||
      frame->frame.parameters < creation->length) return {};
  // A missing original Hole fact is only a proposal. The working class must
  // verify a language-valued heritage before the constructor owns this slot.
  return PrivateClassSignatureAccess::Seal(identity, creator.offset, method.offset, site.class_site, *creation,
      *target, frame->frame, DerivedInitializerSlot{site.retained_member->slot});
}

void ReplacePrefixExit(abc::MethodBody& body, std::vector<abc::BodyInstruction>::iterator at) {
  *at = abc::BodyInstruction{.offset=at->offset,
      .decoded={.opcode=abc::Opcode::kRETURNUNDEFINED,.size=at->decoded.size}};
  body.instructions.erase(std::next(at),body.instructions.end());
}

// The cleanup proof already owns the original handler topology. Keep a
// prefix only when all of its outgoing branches and handlers are inside it
// or reach the single gap. A synthetic exit closes the working module CFG;
// it cannot become an executable return or a claim about the omitted tail.
std::optional<RecordPrefixGap> ProjectRecordPrefix(abc::MethodBody& body,
    const CleanupBody& cleanup, const PrivateNamePreparation& site,
    analysis::SemanticBudget& budget) {
  const auto& original = cleanup.Original();
  if (site.allocation_site.value == 0 || site.allocation_site >= site.installation ||
      original.instructions.size()!=body.instructions.size() || !body.tries.empty() || !body.handlers.empty())
    return {};
  TreeCheckBudget checked(budget);
  const auto bound = std::ranges::lower_bound(body.instructions,site.allocation_site,{},&abc::BodyInstruction::offset);
  if (bound==body.instructions.end() || bound->offset!=site.allocation_site) return {};
  checked.Step(std::bit_width(body.instructions.size())+1);
  for (auto instruction=body.instructions.begin(); instruction!=bound; ++instruction) {
    checked.Step();
    if (instruction->branch_target && *instruction->branch_target>site.allocation_site) return {};
  }
  const auto cut = site.allocation_site.value;
  for (const auto& region : original.tries) {
    checked.Step();
    const bool retained = region.offset.value < cut;
    if (retained && region.length > cut-region.offset.value) return {};
    for (std::size_t i=0; i<region.handler_count; ++i) {
      checked.Step();
      const auto& handler = original.handlers[region.first_handler+i];
      if ((handler.offset.value<cut)!=retained ||
          (retained && handler.length>cut-handler.offset.value)) return {};
    }
  }
  // Older files may encode a zero handler length. The verified rethrow,
  // rather than the optional encoded extent, must still lie on the same side.
  for (const auto& proof : cleanup.Proof().Handlers()) {
    checked.Step();
    const auto begin = original.handlers[proof.handler.value].offset.value;
    const auto rethrow = original.instructions[proof.rethrow.value].offset.value;
    if ((begin<cut)!=(rethrow<cut)) return {};
  }
  const auto& last = original.instructions.back();
  if (last.decoded.size > UINT32_MAX-last.offset.value) return {};
  RecordPrefixGap gap{site.allocation_site,{last.offset.value+last.decoded.size},site.installation};
  budget.work -= checked.Work();
  ReplacePrefixExit(body,bound);
  return gap;
}

std::optional<RecordPrefixGap> ProjectCapturePrefix(abc::MethodBody& body,
    abc::ProfileId profile, const abc::FrameLayout& frame, abc::CodeOffset pc,
    analysis::LexicalSlot slot, TreeCheckBudget& checked) {
  if (!body.tries.empty() || !body.handlers.empty()) return {};
  const auto stop = std::ranges::lower_bound(body.instructions,pc,{},&abc::BodyInstruction::offset);
  if (stop == body.instructions.end() || stop->offset != pc) return {};
  checked.Step(std::bit_width(body.instructions.size()) + 1);
  const auto lifted = analysis::LiftSemanticInstruction(*stop, profile, frame.registers, &frame);
  const auto* instruction = std::get_if<analysis::SemanticInstruction>(&lifted);
  const auto* load = instruction ? std::get_if<analysis::LexicalLoad>(&instruction->operation) : nullptr;
  if (!load || load->address.slot != slot) return {};
  // Every retained edge remains in the prefix or reaches this exact failed
  // access. A branch that actually enters a later instruction needs its own
  // retained region. Throws can leave the method with their original value.
  for (auto at = body.instructions.begin(); at != stop; ++at) {
    checked.Step();
    if (at->branch_target && *at->branch_target > pc) return {};
  }
  const auto& last = body.instructions.back();
  if (last.decoded.size > UINT32_MAX - last.offset.value) return {};
  RecordPrefixGap gap{pc,{last.offset.value + last.decoded.size},pc};
  gap.kind = PrefixGapKind::kCaptureSlot;
  ReplacePrefixExit(body,stop);
  return gap;
}

enum class ClassDirectUses { kUnproved, kPrototype, kMemberReceivers };
ClassDirectUses CheckClassPrototypeReads(const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, abc::EntityOffset method,
    std::span<const PrivateClassDirectUse> reads, analysis::SemanticBudget budget) {
  std::optional<abc::PoolIndex> checked;
  bool receivers_closed = true;
  for (const auto& read : reads) {
    if (budget.work == 0 || !read.prototype_key) return ClassDirectUses::kUnproved;
    receivers_closed &= read.prototype_receivers_closed;
    --budget.work;
    if (read.prototype_key == checked) continue;
    if (!CheckPrototypeKey(file,header,index,method,*read.prototype_key,budget)) return ClassDirectUses::kUnproved;
    checked = read.prototype_key;
  }
  return receivers_closed ? ClassDirectUses::kMemberReceivers : ClassDirectUses::kPrototype;
}

// Join occurrence/home evidence from the entry with relative addresses from
// the already-inspected templates. No lookup by source name or private PC
// pattern. This identifies a field, independently of receiver and effect proof.
std::vector<BoundPrivateFieldUse> BindPrivateFields(const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodInfo& creator, const EnvironmentCleanup& cleanup,
    const PrivateNamePreparation& site, const analysis::PrivateNameWindow& window,
    analysis::SemanticBudget& budget) {
  TreeCheckBudget check(budget);
  try {
    std::vector<BoundPrivateFieldUse> bound;
    const auto add = [&](abc::CodeOffset pc, analysis::CapturedDepth depth) {
      for (const auto& target : cleanup.PrivateTargetsAt(pc)) {
        check.Step();
        const auto& method = index.methods[target.method.value];
        if (method.owner_offset != creator.owner_offset) continue;
        for (const auto& use : cleanup.PrivateAccessesFor(target.method)) {
          check.Step();
          if (use.cell.depth != depth || use.cell.slot.value < window.first.value) continue;
          const auto field = static_cast<std::uint16_t>(use.cell.slot.value - window.first.value);
          if (field >= window.fields) continue;
          if (bound.size() == bound.capacity()) {
            const auto old = bound.capacity();
            const auto next = old + old/2 + 1;
            check.Admit(next,sizeof(BoundPrivateFieldUse));
            bound.reserve(next);
            check.Admit(bound.capacity()-next,sizeof(BoundPrivateFieldUse));
            check.Release(old*sizeof(BoundPrivateFieldUse));
          }
          bound.push_back({pc,method.offset,use.pc,field,use.receiver,use.address,use.action});
        }
      }
    };
    add(site.class_site,{});
    add(site.installation,{});
    if (site.retained_member) add(site.retained_member->creation,site.retained_member->class_depth);
    const auto proved = cleanup.PrivateClassUsesAt(site.class_site);
    const auto members = cleanup.PrivateMemberCreationsAt(site.class_site);
    std::optional<abc::PoolIndex> last;
    bool prototype = false;
    for (auto current = members.begin(); current != members.end();) {
      const auto& member = *current;
      bool same_depth = true;
      do {
        check.Step();
        same_depth &= member.class_depth == current->class_depth;
        ++current;
      } while (current != members.end() && current->prototype_key == member.prototype_key &&
          current->creation == member.creation);
      if (!same_depth) continue;
      if (last != member.prototype_key) {
        check.Step(std::bit_width(proved.size())+1);
        prototype = std::ranges::binary_search(proved,std::optional{member.prototype_key},{},
            &PrivateClassDirectUse::prototype_key);
        if (!prototype) {
          auto remaining = check.Remaining();
          prototype = CheckPrototypeKey(file,header,index,creator.offset,member.prototype_key,remaining);
          check.Step(check.Remaining().work-remaining.work);
        }
        last = member.prototype_key;
      }
      if (prototype) add(member.creation,member.class_depth);
    }
    const auto key = [](const auto& use) { return std::tuple(use.creation,use.method,use.pc,use.field); };
    std::ranges::sort(bound,[&](auto a, auto b) { check.Step(); return a < b; },key);
    const auto duplicates = std::ranges::unique(bound,[&](auto a, auto b) { check.Step(); return a == b; },key);
    bound.erase(duplicates.begin(),duplicates.end());
    budget.work -= check.Work();
    return bound;
  } catch (TreeStructureError) {
    budget.work -= check.Work();
    return {};
  }
}

// The normal reaching-cell proof needs an acyclic activation order. When
// input verification found a cycle and a super operand actually depends on
// local cell state, the phase proof owns the receiver's reaching values and
// the initialization transition. This query grants no operand or guard proof.
bool NeedsReceiverPhase(const FunctionInput& input, analysis::SemanticBudget budget) {
  using namespace analysis;
  const auto& locals = input.Proof().locals;
  if (locals.cells.empty() || !locals.site_order.empty()) return false;

  const auto& method = input.Input();
  TreeCheckBudget checked(budget);
  bool explicit_super = false;
  for (const auto& instruction : method.instructions) {
    checked.Step();
    if (std::holds_alternative<SuperForward>(instruction.operation)) return false;
    explicit_super |= std::holds_alternative<SuperRange>(instruction.operation) ||
                      std::holds_alternative<SuperSpread>(instruction.operation);
  }
  if (!explicit_super) return false;

  std::vector<std::uint8_t> seen;
  std::vector<SsaValueId> pending;
  checked.Array(seen, method.ssa.Values().size());
  checked.Admit(seen.size(), sizeof(SsaValueId));
  pending.reserve(seen.size());
  checked.Admit(pending.capacity() - seen.size(), sizeof(SsaValueId));
  const auto visit = [&](SsaValueId value) {
    checked.Step();
    if (seen[value.value]) return;
    seen[value.value] = true;
    pending.push_back(value);
  };
  for (const auto& read : method.ssa.AllReads()) {
    checked.Step();
    const auto& op = method.instructions[read.instruction.value].operation;
    const auto* guard = std::get_if<SuperCheck>(&op);
    if ((guard && guard->kind != SuperCheckKind::kNoop) ||
        (std::holds_alternative<SuperSpread>(op) && read.ordinal == 0))
      visit(read.value);
  }
  const auto read_lookup = std::bit_width(method.ssa.AllReads().size()) + 1;
  const auto phi_lookup = std::bit_width(method.ssa.AllInputs().size()) + 1;
  for (std::size_t i = 0; i < pending.size(); ++i) {
    checked.Step();
    const auto value = pending[i];
    const auto& origin = method.ssa.Values()[value.value].origin;
    if (std::holds_alternative<PhiValue>(origin)) {
      checked.Step(phi_lookup);
      for (const auto& edge : method.ssa.Inputs(value)) visit(edge.value);
    } else if (const auto* defined = std::get_if<InstructionValue>(&origin)) {
      const auto site = defined->instruction;
      const auto& op = method.instructions[site.value].operation;
      if (std::holds_alternative<LexicalLoad>(op)) {
        checked.Step(std::bit_width(locals.accesses.size()) + 1);
        const auto access = std::lower_bound(locals.accesses.begin(), locals.accesses.end(), site,
            [](const auto& item, InstructionId id) { return item.instruction < id; });
        if (access != locals.accesses.end() && access->instruction == site &&
            access->kind == LocalAccessKind::kLoad) return true;
      }
      const auto* assignment = std::get_if<ScalarAssignment>(&op);
      const auto* operand = assignment ? std::get_if<ScalarValue>(&assignment->expression) : nullptr;
      if (operand && (std::holds_alternative<Accumulator>(*operand) ||
                      std::holds_alternative<abc::RegisterId>(*operand))) {
        checked.Step(read_lookup);
        for (const auto& read : method.ssa.Reads(site)) visit(read.value);
      }
    }
  }
  return false;
}
}  // namespace

static std::variant<FileFunction, FunctionFileFailure> ReadFunctionValuesImpl(
    const corpus::AbcFile& file, const abc::Header& header, const abc::MetadataIndex& index,
    abc::MethodPosition position, RouteInputIdentity identity, InputCaptureMode mode,
    analysis::SemanticBudget budget, const RecordModuleContext* modules, const FunctionContext* owner,
    const ParentModuleInput* modules_input, FunctionBodyMode body_mode,
    const InheritedModuleInput* inherited, const abc::MethodLookup* lookup,
    std::uint32_t instruction_count_hint, std::span<const analysis::PrivateFieldSite> private_fields,
    PrivateEntryAttempt* private_entry, const ClassPrivateInstallation* private_class,
    const CaptureOccurrence* capture_cut) {
  using Error = FunctionFileError;
  try {
    auto bytes = budget.bytes;
    const auto admit = [&](std::size_t count, std::size_t width) {
      if (count > bytes / width) throw Error::kResourceLimit;
      bytes -= count * width;
    };
    const auto arena = [&]<class T>(const std::vector<T>& values) { admit(values.capacity(), sizeof(T)); };
    if (!IsSourceContract(identity.contract) || identity.profile != header.profile || identity.abc_version != header.version ||
        identity.file_size != header.file_size) throw Error::kIdentity;
    if (file.Size() != header.file_size || file.CheckReadConsistency()) throw Error::kChanged;
    if (position.value >= index.methods.size() || !index.methods[position.value].code) throw Error::kMethod;
    const auto& method = index.methods[position.value];
    admit(1, sizeof(FileFunction));
    const auto call = abc::ReadCallType(file, header, index, method.annotations, {bytes});
    if (const auto* error = std::get_if<abc::MetadataError>(&call)) return FunctionFileFailure{*error};
    const auto framed = abc::BuildFrameLayout(method.code->registers, method.code->arguments,
        abc::DecodeCallFlags(std::get<abc::CallType>(call).value));
    if (const auto* error = std::get_if<abc::FrameError>(&framed)) return FunctionFileFailure{*error};
    const auto frame = std::get<abc::FrameLayout>(framed);
    auto decoded = abc::DecodeMethodBody(file, header.profile, *method.code, {bytes, instruction_count_hint});
    if (const auto* error = std::get_if<abc::BodyFailure>(&decoded)) return FunctionFileFailure{*error};
    auto body = std::get<abc::MethodBody>(std::move(decoded));
    // Exception-transparent rethrow regions are semantically absent; the
    // method then takes the normal route (analysis/transparent_rethrow.h).
    static_cast<void>(analysis::EraseTransparentRethrowRegions(body));
    arena(body.instructions); arena(body.tries); arena(body.handlers);
    std::optional<RecordPrefixGap> prefix;
    if (capture_cut) {
      if (body_mode != FunctionBodyMode::kOriginal || !capture_cut->source ||
          capture_cut->source->method != method.offset || !capture_cut->source->pc ||
          capture_cut->source->pc != capture_cut->source->working_pc)
        throw Error::kIdentity;
      TreeCheckBudget checked({bytes,budget.work});
      prefix = ProjectCapturePrefix(body,header.profile,frame,*capture_cut->source->pc,
          capture_cut->cell.slot,checked);
      if (!prefix) throw Error::kIdentity;
      budget.work -= checked.Work();
    }
    // A certified stored instance initializer runs as native class fields:
    // its base-constructor entry (or derived post-super) event becomes class
    // syntax, not a statement.
    if (const auto* context = owner ? owner->ClassContext() : nullptr;
        context && context->Constructor() && context->InstanceInitializer()) {
      const auto callable = owner->Callable();
      if (callable != CallableKind::kBaseConstructor && callable != CallableKind::kDerivedConstructor)
        return FunctionFileFailure{InstanceInitializationError::kCall};
      if (private_class) {
        const auto* initializer = private_class->ConstructorInitializer(method.offset);
        if (!initializer) return FunctionFileFailure{InstanceInitializationError::kCall};
        const auto result = ProjectPrivateInstanceInitialization(body, frame, *initializer, callable,
            *context->InstanceInitializer(), {bytes, budget.work}, header.profile);
        if (const auto* error = std::get_if<InstanceInitializationError>(&result)) return FunctionFileFailure{*error};
      } else {
        const auto projected = callable == CallableKind::kBaseConstructor
            ? ProjectInstanceInitialization(body, frame, *context->InstanceInitializer(), {bytes, budget.work}, header.profile)
            : ProjectDerivedInstanceInitialization(body, frame, *context->InstanceInitializer(),
                {bytes, budget.work}, header.profile);
        if (const auto* error = std::get_if<InstanceInitializationError>(&projected)) return FunctionFileFailure{*error};
      }
    }
    std::unique_ptr<CleanupBody> cleanup;
    std::vector<CapturedBaseInitializer> captured_initializers;
    bool module_cleanup = false;
    const bool private_class_entry = body_mode == FunctionBodyMode::kPrivateClassEntry;
    if (body_mode == FunctionBodyMode::kCleanupEntry || private_class_entry) {
      module_cleanup = modules && modules->OrdinarySynchronous(file, method.owner_offset);
      const bool script_cleanup = modules && GlobalScripts(identity.contract) &&
          modules->GlobalScriptOwner(file, method.owner_offset);
      if (owner || (!module_cleanup && !script_cleanup) || frame.parameters ||
          (private_class_entry && (!module_cleanup || modules_input || inherited)) ||
          method.name != abc::kDefaultEntryMethod) throw Error::kIdentity;
      const MethodConstants constants(file, header, index, method.offset, {});
      std::optional<CleanupCaptureContext> captures;
      if (module_cleanup && lookup) {
        const bool prove_initializer = private_entry && !modules_input && !inherited &&
            kSourceResourceFailures == ResourceFailureScope::kExcluded;
        captures.emplace(constants, *lookup, prove_initializer ? &captured_initializers : nullptr);
      }
      auto projected = CleanupBody::Project(body,header.profile,frame,{bytes,budget.work},
          captures ? &*captures : nullptr);
      if (const auto* failure = std::get_if<CleanupFailure>(&projected)) return FunctionFileFailure{*failure};
      auto& checked = std::get<CleanupBody>(projected);
      admit(checked.AllocatedBytes(),1);
      arena(captured_initializers);
      cleanup = std::make_unique<CleanupBody>(std::move(checked));
    }
    analysis::SemanticBudget input_budget{bytes,budget.work};
    const auto globals = modules && modules->Attributes(file, method.owner_offset) &&
        !modules->ForOwner(file, method.owner_offset) && GlobalScripts(identity.contract)
        ? analysis::GlobalReadValues::kLanguage : analysis::GlobalReadValues::kUnknown;
    const auto module_policy = modules ? modules->ExternalReadPolicy(file, method.owner_offset)
                                      : analysis::ModuleReadPolicy::kExact;
    const auto module_storage = modules ? modules->Storage(file, method.owner_offset) : ModuleStorage::kUnproved;
    const auto verify_input = [&] {
      return FunctionInput::Build(identity,method.offset,method.owner_offset,body,frame,mode,
          input_budget,owner,modules_input,globals,inherited,private_fields,module_policy,module_storage);
    };
    const auto try_private_entry = [&]() -> std::optional<decltype(verify_input())> {
      const bool consider_full_entry = private_entry && module_cleanup && !owner && !modules_input && !inherited &&
          !cleanup->Proof().PrivateNames().empty();
      if (!private_class_entry && !consider_full_entry) return std::nullopt;
      // CleanupBody::Project detached only the verified cleanup handlers.
      // Bind the original private-name window before editing any instruction.
      TreeCheckBudget checked(input_budget);
      const auto& proof = cleanup->Proof();
      const auto candidates = proof.PrivateNames();
      std::vector<analysis::PrivateInstallationSite> installations;
      checked.Admit(candidates.size(), sizeof(analysis::PrivateInstallationSite));
      installations.reserve(candidates.size());
      checked.Admit(installations.capacity() - candidates.size(),
          sizeof(analysis::PrivateInstallationSite));
      std::vector<PrivateEntryInput> entry_input;
      if (consider_full_entry) {
        if (!lookup) return std::nullopt;
        checked.Admit(candidates.size(), sizeof(PrivateEntryInput));
        entry_input.reserve(candidates.size());
        checked.Admit(entry_input.capacity() - candidates.size(), sizeof(PrivateEntryInput));
      }
      for (const auto& candidate : candidates) {
        checked.Step(1 + candidate.direct_domains.size());
        const auto window = ReadPrivateNameWindow(
            file, header, index, method.offset, candidate, checked.Remaining());
        const bool bound = window && proof.CapturesPreserve(candidate, *window) &&
            proof.EntryPreserves(candidate, *window) && proof.CapturesKeepNamesPrivate(candidate, *window);
        if (consider_full_entry) {
          if (!bound || !candidate.retained_member || !window->fields || window->methods || window->instance_brand)
            return std::nullopt;
          // Carry the creator's constructor binding and private field window
          // to the working class, which owns the final callable-kind check.
          auto signature = ReadPrivateClassSignature(file, header, index, *lookup, method, frame,
              *cleanup, candidate, identity, checked, captured_initializers);
          if (!signature) return std::nullopt;
          entry_input.push_back({candidate.installation, std::move(*signature), *window});
        }
        if (bound) installations.push_back({candidate.installation, candidate.creation});
      }
      if (consider_full_entry) {
        admit(entry_input.capacity(), sizeof(PrivateEntryInput));
        private_entry->input = std::move(entry_input);
        private_entry->selected = true;
      }
      // Explicit probes still diagnose missing premises at their original
      // instructions. Automatic admission requires every private site above.
      return FunctionInputAccess::BuildEntry(identity, method, body, frame, mode, checked.Remaining(), installations, module_policy);
    };
    auto proven = [&] {
      if (auto candidate = try_private_entry()) return std::move(*candidate);
      return verify_input();
    }();
    if (auto* error = std::get_if<FunctionInputFailure>(&proven)) {
      if (auto* failure = std::get_if<analysis::SemanticProofFailure>(&error->cause)) {
        failure->allocated_bytes += budget.bytes - bytes;
        failure->work_units += method.code->instruction_bytes;
      }
      if (auto* failure = std::get_if<analysis::SemanticFailure>(&error->cause);
          failure && failure->kind == analysis::SemanticError::kUnnormalizedGeneratorEntry) {
        failure->allocated_bytes += budget.bytes - bytes;
        failure->work_units += method.code->instruction_bytes;
      }
      if (auto* failure = std::get_if<analysis::SemanticFailure>(&error->cause);
          module_cleanup && !private_class_entry && (!private_entry || !private_entry->selected) &&
          failure && failure->kind == analysis::SemanticError::kUnprovedPrivateName) {
        const auto* site = cleanup->Proof().PrivateNamesAt(error->working_pc.value_or(failure->pc));
        const auto window = site ? ReadPrivateNameWindow(file,header,index,method.offset,*site,{bytes,budget.work})
                                 : std::nullopt;
        if (window) {
          failure->kind = analysis::SemanticError::kUnprovedPrivateNameLifetime;
          if (!site->module_stores.empty()) {
            failure->kind = analysis::SemanticError::kUnprovedPrivateNameObservers;
            switch (CheckClassPrototypeReads(file,header,index,method.offset,
                cleanup->Proof().PrivateClassUsesAt(site->class_site),{bytes,budget.work})) {
              case ClassDirectUses::kUnproved: break;
              case ClassDirectUses::kPrototype:
                failure->kind = analysis::SemanticError::kUnprovedPrivateNameMemberEffects;
                break;
              case ClassDirectUses::kMemberReceivers:
                // Member home/receiver identity leaves key evaluation, method
                // lifetimes, and indirect capture effects to the source owner.
                if (site->retained_member) {
                  const auto slot = site->retained_member->slot.value;
                  const auto end = std::size_t{window->first.value}+window->fields+window->methods+
                      window->instance_brand.has_value();
                  if (slot>=window->first.value && slot<end) {
                    failure->kind = analysis::SemanticError::kUnprovedPrivateNameMemberEffects;
                    break;
                  }
                }
                failure->kind = analysis::SemanticError::kUnprovedPrivateNameMemberLifetimes;
                break;
            }
          }
        }
        if (window) {
          input_budget.work -= std::min<std::uint64_t>(input_budget.work,body.instructions.size());
          prefix = ProjectRecordPrefix(body,*cleanup,*site,input_budget);
          if (prefix) {
            prefix->private_slots_preserved_by_captures = cleanup->Proof().CapturesPreserve(*site, *window);
            prefix->private_slots_preserved_by_entry = cleanup->Proof().EntryPreserves(*site, *window);
            if (prefix->private_slots_preserved_by_captures && prefix->private_slots_preserved_by_entry &&
                cleanup->Proof().CapturesKeepNamesPrivate(*site,*window))
              prefix->private_installation = analysis::PrivateInstallationSite{site->installation, site->creation};
          }
          if (prefix && lookup && site->retained_member &&
              failure->kind == analysis::SemanticError::kUnprovedPrivateNameMemberLifetimes) {
            auto fields = ReadPrivateFieldInitialization(file, header, index, *lookup, method,
                *site->retained_member, *window, input_budget);
            if (fields) {
              prefix->verified_private_fields = fields->order.size();
              auto declarations = std::move(fields->declarations);
              fields.reset();
              auto call_budget = input_budget;
              // The field proof already admitted this vector. Keep its live
              // storage charged while reading the constructor.
              call_budget.bytes -= declarations.capacity() * sizeof(PrivateFieldDeclaration);
              if (auto call = ReadPrivateInitializerCall(file, header, index, *lookup, method, *site, identity, call_budget)) {
                prefix->verified_private_initializer_call = call->pc;
                if (prefix->private_installation) prefix->class_signature = std::move(call->signature);
              }
              if (prefix->private_installation && prefix->verified_private_initializer_call && !declarations.empty() &&
                  declarations.capacity() <= bytes / sizeof(PrivateFieldDeclaration)) {
                arena(declarations);
                input_budget.bytes = bytes;
                prefix->private_field_declarations = std::move(declarations);
              }
            }
          }
          if (prefix && prefix->private_installation &&
              failure->kind == analysis::SemanticError::kUnprovedPrivateNameMemberLifetimes) {
            auto bound = BindPrivateFields(file,header,index,method,cleanup->Proof(),*site,*window,input_budget);
            arena(bound);
            input_budget.bytes = bytes;
            prefix->private_field_uses = std::move(bound);
          }
        }
      }
      if (!prefix) return FunctionFileFailure{*error};
      auto recovered = verify_input();
      if (!std::holds_alternative<FunctionInput>(recovered)) return FunctionFileFailure{*error};
      proven = std::move(recovered);
    }
    auto input = std::get<FunctionInput>(std::move(proven));
    admit(input.AllocatedBytes(), 1);
    if (body_mode == FunctionBodyMode::kSelectReceiverPhase &&
        NeedsReceiverPhase(input, {bytes, budget.work}))
      return FunctionFileFailure{Error::kPhasedReceiver};
    auto prepared = BuildFunctionValues(input, body, frame, {bytes, budget.work});
    if (const auto* error = std::get_if<FunctionValueFailure>(&prepared)) return FunctionFileFailure{*error};
    auto values = std::get<FunctionValues>(std::move(prepared));
    const auto& graph = values.graph;
    arena(graph.blocks); arena(graph.edges); arena(graph.ops); arena(graph.values); arena(graph.uses);
    arena(graph.origins); arena(graph.exceptional_exits); arena(graph.input.sites); arena(graph.input.values);
    if (values.environments) admit(values.environments->allocated_bytes, 1);
    if (values.cells) admit(values.cells->allocated_bytes, 1);
    admit(values.modules.allocated_bytes, 1);
    admit(values.classes.allocated_bytes, 1);
    admit(values.initializers.allocated_bytes, 1);
    std::optional<ModuleReads> module_reads;
    if (modules) {
      if (modules->record() != method.owner_offset) throw Error::kIdentity;
      const auto module = modules->ForOwner(file, method.owner_offset);
      auto resolved = ResolveModuleReads(file, header, module.get(), graph, {bytes, budget.work}, identity.contract);
      if (const auto* error = std::get_if<ModuleReadFailure>(&resolved)) return FunctionFileFailure{*error};
      module_reads = std::get<ModuleReads>(std::move(resolved));
      admit(module_reads->allocated_bytes, 1);
    }
    std::unique_ptr<RecordPrefixGap> gap;
    if (prefix) {
      admit(1,sizeof(RecordPrefixGap));
      gap = std::make_unique<RecordPrefixGap>(std::move(*prefix));
    }
    if (file.CheckReadConsistency()) throw Error::kChanged;
    return FileFunction{std::move(body), frame, std::move(input), std::move(values),
        budget.bytes - bytes, std::move(module_reads), {}, std::move(cleanup), {}, {}, std::move(gap)};
  } catch (TreeStructureError error) {
    return FunctionFileFailure{error == TreeStructureError::kWorkLimit
        ? FunctionInputFailure{FunctionInputError::kWorkLimit}
        : FunctionInputFailure{FunctionInputError::kResourceLimit}};
  } catch (Error error) { return FunctionFileFailure{error};
  } catch (const std::bad_alloc&) { return FunctionFileFailure{Error::kResourceLimit};
  } catch (const std::length_error&) { return FunctionFileFailure{Error::kResourceLimit}; }
}
std::variant<FileFunction, FunctionFileFailure> ReadFunctionValues(
    const corpus::AbcFile& file, const abc::Header& header, const abc::MetadataIndex& index,
    abc::MethodPosition position, RouteInputIdentity identity, InputCaptureMode mode,
    analysis::SemanticBudget budget, const RecordModuleContext* modules, const FunctionContext* owner,
    const ParentModuleInput* modules_input, FunctionBodyMode body_mode,
    const InheritedModuleInput* inherited, const abc::MethodLookup* lookup,
    std::uint32_t instruction_count_hint, std::span<const analysis::PrivateFieldSite> private_fields,
    PrivateEntryAttempt* private_entry, const ClassPrivateInstallation* private_class) {
  return ReadFunctionValuesImpl(file,header,index,position,identity,mode,budget,modules,owner,modules_input,
      body_mode,inherited,lookup,instruction_count_hint,private_fields,private_entry,private_class,nullptr);
}

std::variant<FileFunction, FunctionFileFailure> ReadFunctionCapturePrefix(
    const corpus::AbcFile& file, const abc::Header& header, const abc::MetadataIndex& index,
    abc::MethodPosition position, RouteInputIdentity identity, analysis::SemanticBudget budget,
    const RecordModuleContext* modules, const FunctionContext& owner, const ParentModuleInput* modules_input,
    const InheritedModuleInput* inherited, const abc::MethodLookup& lookup,
    std::uint32_t instruction_count_hint, const CaptureOccurrence& cut) {
  return ReadFunctionValuesImpl(file,header,index,position,identity,InputCaptureMode::kConditional,
      budget,modules,&owner,modules_input,FunctionBodyMode::kOriginal,inherited,&lookup,
      instruction_count_hint,{},nullptr,nullptr,&cut);
}

std::variant<std::shared_ptr<const ClassPrivateInstallations>, ClassInitializerError>
ReadClassPrivateInstallations(const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    const FileFunction& function, analysis::SemanticBudget budget,
    std::span<const PrivateEntryInput> entry_input) {
  using Error = ClassInitializerError;
  if (!function.cleanup || function.record_prefix_gap) return Error::kInput;
  const auto candidates = function.cleanup->Proof().PrivateNames();
  if (candidates.empty()) return std::shared_ptr<const ClassPrivateInstallations>{};
  if (!entry_input.empty() && entry_input.size() != candidates.size()) return Error::kInput;
  const auto& input = function.input;
  const auto position = lookup.Find(input.Method());
  if (!position || position->value >= index.methods.size()) return Error::kInput;
  const auto& method = index.methods[position->value];
  if (method.offset != input.Method() || method.owner_offset != input.Record() ||
      file.CheckReadConsistency()) return Error::kInput;
  try {
    TreeCheckBudget checked(budget);
    auto result = std::allocate_shared<ClassPrivateInstallations>(
        RecoveryAllocator<ClassPrivateInstallations>(checked));
    checked.Admit(candidates.size(), sizeof(ClassPrivateInstallation));
    result->sites.reserve(candidates.size());
    checked.Admit(result->sites.capacity() - candidates.size(), sizeof(ClassPrivateInstallation));
    const ClassCreator creator{function};
    const auto& graph = creator.Graph();
    const auto at = [&](abc::CodeOffset pc) -> std::optional<analysis::OpId> {
      checked.Step(std::bit_width(creator.Instructions().size()) + 1);
      const auto site = creator.FindSite(pc);
      return site && site->value < graph.input.sites.size() ? graph.input.sites[site->value] : std::nullopt;
    };
    for (std::size_t i = 0; i < candidates.size(); ++i) {
      checked.Step();
      const auto& site = candidates[i];
      if (!site.retained_member) return Error::kInput;
      const auto installation = at(site.installation);
      const auto creation = at(site.class_site);
      const auto store = at(site.retained_member->store);
      if (!installation || !creation || !store) return Error::kInput;
      std::optional<PrivateEntryInput> standalone;
      if (entry_input.empty()) {
        auto signature = ReadPrivateClassSignature(file, header, index, lookup, method, function.frame,
            *function.cleanup, site, input.Identity(), checked);
        if (!signature) return Error::kInput;
        checked.Step(1 + site.direct_domains.size());
        const auto window = ReadPrivateNameWindow(file, header, index, method.offset, site, checked.Remaining());
        if (!window) return Error::kInput;
        standalone.emplace(site.installation, std::move(*signature), *window);
      }
      const auto& raw = standalone ? *standalone : entry_input[i];
      if (raw.installation != site.installation || raw.signature.ClassSite() != site.class_site ||
          !raw.signature.Matches(input.Identity(), method.offset, raw.signature.ConstructorMethod()))
        return Error::kInput;
      const analysis::PrivateInstallationSite witness{site.installation, site.creation};
      auto bound = ClassPrivateInstallation::Bind(graph, {*creation, *store, *installation,
          *function.cleanup, raw.signature, witness, header.profile, function.frame}, checked.Remaining());
      if (const auto* error = std::get_if<Error>(&bound)) return *error;
      auto& fact = std::get<ClassPrivateInstallation>(bound);
      checked.Step(fact.Work());
      ClassPrivateInstallationAccess::SetWindow(fact, raw.window);
      result->sites.push_back(std::move(fact));
    }
    std::sort(result->sites.begin(), result->sites.end(), [&](const auto& a, const auto& b) {
      checked.Step();
      return a.Creation() < b.Creation();
    });
    if (file.CheckReadConsistency()) return Error::kInput;
    result->allocated_bytes = checked.ActiveBytes();
    result->work = checked.Work();
    return std::shared_ptr<const ClassPrivateInstallations>(std::move(result));
  } catch (TreeStructureError error) {
    return error == TreeStructureError::kWorkLimit ? Error::kWorkLimit : Error::kResourceLimit;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace abcd::source

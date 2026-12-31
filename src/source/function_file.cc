// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../analysis/skipped_branches.h"
#include "function_file.h"
#include "frame_entry.h"
#include "local_import_branch.h"
#include "loop_forest.h"
#include "private_method_load.h"
#include "record_module_reads.h"
#include "abcd/analysis/transparent_rethrow.h"

#include <algorithm>
#include <bit>
#include <map>
#include "abcd/abc/string_entity.h"
#include <new>
#include <stdexcept>
#include <tuple>
#include "abcd/abc/call_type.h"
#include "abcd/abc/method_attributes.h"
#include "abcd/source/method_context.h"
#include "class_creator.h"
#include "class_tree_context.h"
#include "class_prototype.h"
#include "recovery_scratch.h"
#include "tree_checks.h"

namespace abcd::source {
struct FunctionInputAccess {
  static void AssumeLocalImport(FunctionInput& input) { input.assumes_local_import_ = true; }
  static std::variant<FunctionInput, FunctionInputFailure> BuildEntry(
      RouteInputIdentity identity, const abc::MethodInfo& method,
      const abc::MethodBody& body, const abc::FrameLayout& frame, InputCaptureMode mode, std::span<const analysis::PrivateInstallationSite> installations,
      const FunctionContext* owner, const ParentModuleInput* modules, analysis::GlobalReadValues globals,
      const InheritedModuleInput* inherited, std::span<const analysis::PrivateFieldSite> fields,
      analysis::ModuleReadPolicy module_reads, ModuleStorage module_storage) {
    return FunctionInput::BuildInput(identity, method.offset, method.owner_offset, body, frame, mode,
        owner, modules, globals, inherited, fields, installations, module_reads, module_storage);
  }
};
struct ClassPrivateInstallationAccess {
  static void SetTemplates(ClassPrivateInstallation& installation, PrivateTemplateTable table) {
    installation.templates_ = std::make_shared<const PrivateTemplateTable>(std::move(table));
  }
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
    const PrivateNamePreparation& site, abc::PrivateClassBuffer* templates = nullptr) {
  const auto reference = abc::ResolvePoolReference(file,header,index,method,
      site.creation.methods,abc::PoolEntityKind::kLiteralArray);
  const auto* pool = std::get_if<abc::PoolReference>(&reference);
  if (!pool) return {};
  const auto literal = abc::ReadLiteralArray(file,header,pool->offset);
  const auto* array = std::get_if<abc::LiteralArray>(&literal);
  if (!array) return {};
  auto layout = abc::DecodePrivateClassBuffer(*array);
  auto* buffer = std::get_if<abc::PrivateClassBuffer>(&layout);
  if (!buffer) return {};
  const auto proof = analysis::ProvePrivateNameWindow(site.creation,*buffer,site.allocation,site.direct_domains);
  const auto* window = std::get_if<analysis::PrivateNameWindow>(&proof);
  if (templates && window) *templates = std::move(*buffer);
  return window ? std::optional{*window} : std::nullopt;
}

struct PrivateMethodBody {
  std::shared_ptr<const abc::MethodBody> body;
  abc::FrameLayout frame;
  abc::FunctionKind kind;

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
    const abc::MethodInfo& method) {
  const auto attributes = abc::DecodeMethodAttributes(method.access_flags, header.profile);
  const auto* flags = std::get_if<abc::MethodAttributes>(&attributes);
  if (!flags || flags->sendable) return {};
  const auto call = abc::ReadCallType(file, header, index, method.annotations);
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
    abc::MethodPosition position) {
  const auto& method = index.methods[position.value];
  const auto frame = ReadPrivateMethodFrame(file, header, index, method);
  if (!frame) return {};
  auto decoded = abc::BorrowMethodBody(file, header.profile, *method.code);
  auto* body = std::get_if<std::shared_ptr<const abc::MethodBody>>(&decoded);
  if (!body) return {};
  return PrivateMethodBody{std::move(*body), frame->frame, frame->kind, position};
}

// Bind template ordinals to the runtime method interval, not the field
// ordinals. A reflected length alone cannot establish default/rest parameters.
std::vector<PrivateMethodSignature> PrivateSignatures(const corpus::AbcFile& file,
    const abc::Header& header, const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    const abc::MethodInfo& creator, const abc::PrivateClassBuffer& templates,
    const analysis::PrivateNameWindow& window, bool check_body = false) {
  std::vector<PrivateMethodSignature> result;
  result.reserve(templates.methods.size());
  for (std::size_t ordinal = 0; ordinal < templates.methods.size(); ++ordinal) {
    const auto& member = templates.methods[ordinal];
    const auto target = lookup.Find(member.target);
    if (!target || target->value >= index.methods.size()) continue;
    const auto& method = index.methods[target->value];
    if (!method.code || method.owner_offset != creator.owner_offset) continue;
    const auto frame = ReadPrivateMethodFrame(file,header,index,method);
    if (!frame || frame->frame.parameters < member.length) continue;
    // Only a complete class rechecks reflected length against the recovered
    // default or rest parameters. A partial signature has no such witness.
    if (frame->frame.parameters != member.length &&
        (!check_body || member.kind != abc::ClassMethodKind::kOrdinary)) continue;
    const auto arity = ClassAccessorArity(member.kind);
    if (arity && (*arity != member.length || frame->kind != abc::FunctionKind::kNone)) continue;
    if (member.kind == abc::ClassMethodKind::kAsyncGenerator) continue;
    switch (frame->kind) {
      case abc::FunctionKind::kNone:
      case abc::FunctionKind::kGenerator: break;
      case abc::FunctionKind::kAsync:
        if (member.kind != abc::ClassMethodKind::kOrdinary) continue;
        break;
      default: continue;
    }
    const auto slot = std::size_t{window.first.value} + window.fields + ordinal;
    result.push_back({*target, static_cast<std::uint16_t>(ordinal), {static_cast<std::uint16_t>(slot)},
        ordinal < templates.instance_methods ? abc::ClassPlacement::kPrototype : abc::ClassPlacement::kStatic,
        member.kind, frame->kind, member.length, frame->frame});
  }
  return result;
}

std::optional<PrivateFieldInitialization> ReadPrivateFieldInitialization(const corpus::AbcFile& file,
    const abc::Header& header, const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    const abc::MethodInfo& creator, const RetainedPrivateClassMember& member,
    const analysis::PrivateNameWindow& window) {
  if (!window.fields && !window.instance_brand) return {};
  const auto target = ResolvePrivateMethod(file, header, index, lookup, creator, member.method);
  if (!target) return {};
  const auto method = ReadPrivateMethodBody(file, header, index, *target);
  if (!method) return {};
  auto proven = ProvePrivateFieldInitialization(*method->body, header.profile, method->frame,
      window, member.class_depth);
  auto* fields = std::get_if<PrivateFieldInitialization>(&proven);
  if (!fields) return {};
  // An unresolved literal invalidates the fragment, not the field-order proof.
  std::map<abc::PoolIndex, std::shared_ptr<const std::u16string>> texts;
  for (auto& declaration : fields->declarations) {
    auto* literal = std::get_if<PrivateFieldString>(&declaration.value);
    if (!literal) continue;
    auto& text = texts[literal->value];
    if (!text) {
      const auto reference = abc::ResolvePoolReference(file, header, index, index.methods[target->value].offset,
          literal->value, abc::PoolEntityKind::kString);
      const auto* pool = std::get_if<abc::PoolReference>(&reference);
      if (!pool) break;
      auto decoded = abc::ReadStringEntity(file, header, pool->offset);
      auto* value = std::get_if<std::u16string>(&decoded);
      if (!value) break;
      text = std::make_shared<const std::u16string>(std::move(*value));
    }
    literal->text = text;
  }
  if (std::ranges::any_of(texts, [](const auto& item) { return !item.second; }))
    fields->declarations.clear();
  return std::move(*fields);
}

enum class PrivateConstructorRead { kFragment, kCompleteClass };
struct PrivateInitializerCall {
  abc::CodeOffset pc;
  std::optional<PrivateClassSignature> signature;
};

std::optional<PrivateInitializerCall> ReadPrivateInitializerCall(const corpus::AbcFile& file,
    const abc::Header& header, const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    const abc::MethodInfo& creator, const PrivateNamePreparation& site, RouteInputIdentity identity, PrivateConstructorRead read = PrivateConstructorRead::kFragment,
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
  const auto method = ReadPrivateMethodBody(file, header, index, *target);
  if (!method || (method->kind != abc::FunctionKind::kBaseConstructor && method->kind != abc::FunctionKind::kNone))
    return {};
  const bool complete = read == PrivateConstructorRead::kCompleteClass;
  const auto prefix = complete && kSourceResourceFailures == ResourceFailureScope::kExcluded
      ? BaseInitializationPrefix::kUnobservedReceiver : BaseInitializationPrefix::kInert;
  const auto matched = ProveBaseInstanceInitialization(*method->body, method->frame,
      site.retained_member->slot, header.profile, prefix);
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
    const PrivateNamePreparation& site, RouteInputIdentity identity, std::span<const CapturedBaseInitializer> captured = {}) {
  if (site.base_class) {
    auto proved = ReadPrivateInitializerCall(file, header, index, lookup, creator, site, identity, PrivateConstructorRead::kCompleteClass, captured);
    return proved ? std::move(proved->signature) : std::nullopt;
  }
  if (!site.retained_member) return {};
  const auto& code = cleanup.Original().instructions;
  const auto at = std::ranges::lower_bound(code, site.class_site, {}, &abc::BodyInstruction::offset);
  if (at == code.end() || at->offset != site.class_site) return {};
  const auto lifted = analysis::LiftSemanticInstruction(*at, header.profile, creator_frame.registers, &creator_frame);
  const auto* operation = std::get_if<analysis::SemanticInstruction>(&lifted);
  const auto* creation = operation ? std::get_if<analysis::ClassCreation>(&operation->operation) : nullptr;
  if (!creation || creation->kind != abc::ClassKind::kOrdinary) return {};
  const auto target = ResolvePrivateMethod(file, header, index, lookup, creator, creation->constructor);
  if (!target) return {};
  const auto& method = index.methods[target->value];
  const auto frame = ReadPrivateMethodFrame(file, header, index, method);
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
    const CleanupBody& cleanup, const PrivateNamePreparation& site) {
  const auto& original = cleanup.Original();
  if (site.allocation_site.value == 0 || site.allocation_site >= site.installation ||
      original.instructions.size()!=body.instructions.size() || !body.tries.empty() || !body.handlers.empty())
    return {};
  const auto bound = std::ranges::lower_bound(body.instructions,site.allocation_site,{},&abc::BodyInstruction::offset);
  if (bound==body.instructions.end() || bound->offset!=site.allocation_site) return {};
  for (auto instruction=body.instructions.begin(); instruction!=bound; ++instruction) {
    if (instruction->branch_target && *instruction->branch_target>site.allocation_site) return {};
  }
  const auto cut = site.allocation_site.value;
  for (const auto& region : original.tries) {
    const bool retained = region.offset.value < cut;
    if (retained && region.length > cut-region.offset.value) return {};
    for (std::size_t i=0; i<region.handler_count; ++i) {
      const auto& handler = original.handlers[region.first_handler+i];
      if ((handler.offset.value<cut)!=retained ||
          (retained && handler.length>cut-handler.offset.value)) return {};
    }
  }
  // Older files may encode a zero handler length. The verified rethrow,
  // rather than the optional encoded extent, must still lie on the same side.
  for (const auto& proof : cleanup.Proof().Handlers()) {
    const auto begin = original.handlers[proof.handler.value].offset.value;
    const auto rethrow = original.instructions[proof.rethrow.value].offset.value;
    if ((begin<cut)!=(rethrow<cut)) return {};
  }
  const auto& last = original.instructions.back();
  if (last.decoded.size > UINT32_MAX-last.offset.value) return {};
  RecordPrefixGap gap{site.allocation_site,{last.offset.value+last.decoded.size},site.installation};
  ReplacePrefixExit(body,bound);
  return gap;
}

std::optional<RecordPrefixGap> ProjectCapturePrefix(abc::MethodBody& body,
    abc::ProfileId profile, const abc::FrameLayout& frame, abc::CodeOffset pc,
    analysis::LexicalSlot slot) {
  if (!body.tries.empty() || !body.handlers.empty()) return {};
  const auto stop = std::ranges::lower_bound(body.instructions,pc,{},&abc::BodyInstruction::offset);
  if (stop == body.instructions.end() || stop->offset != pc) return {};
  const auto lifted = analysis::LiftSemanticInstruction(*stop, profile, frame.registers, &frame);
  const auto* instruction = std::get_if<analysis::SemanticInstruction>(&lifted);
  const auto* load = instruction ? std::get_if<analysis::LexicalLoad>(&instruction->operation) : nullptr;
  if (!load || load->address.slot != slot) return {};
  // Every retained edge remains in the prefix or reaches this exact failed
  // access. A branch that actually enters a later instruction needs its own
  // retained region. Throws can leave the method with their original value.
  for (auto at = body.instructions.begin(); at != stop; ++at) {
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
    std::span<const PrivateClassDirectUse> reads) {
  std::optional<abc::PoolIndex> checked;
  bool receivers_closed = true;
  for (const auto& read : reads) {
    if (!read.prototype_key) return ClassDirectUses::kUnproved;
    receivers_closed &= read.prototype_receivers_closed;
    if (read.prototype_key == checked) continue;
    if (!CheckPrototypeKey(file,header,index,method,*read.prototype_key)) return ClassDirectUses::kUnproved;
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
    std::span<const PrivateMethodSignature> methods) {
  try {
    std::vector<BoundPrivateFieldUse> bound;
    const auto add = [&](abc::CodeOffset pc, analysis::CapturedDepth depth) {
      for (const auto& target : cleanup.PrivateTargetsAt(pc)) {
        const auto& method = index.methods[target.method.value];
        if (method.owner_offset != creator.owner_offset) continue;
        for (const auto& use : cleanup.PrivateAccessesFor(target.method)) {
          if (use.cell.depth != depth || use.cell.slot.value < window.first.value) continue;
          auto field = static_cast<std::uint16_t>(use.cell.slot.value - window.first.value);
          std::optional<analysis::PrivateMethodLoad> load;
          if (field >= window.fields) {
            load = ResolvePrivateMethodLoad(window, methods, use);
            if (!load) continue;
            field = load->address.slot.value;
          }
          if (bound.size() == bound.capacity()) {
            const auto old = bound.capacity();
            const auto next = old + old/2 + 1;
            bound.reserve(next);
          }
          bound.push_back({pc,method.offset,use.pc,field,use.receiver,use.address,use.action,load});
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
        same_depth &= member.class_depth == current->class_depth;
        ++current;
      } while (current != members.end() && current->prototype_key == member.prototype_key &&
          current->creation == member.creation);
      if (!same_depth) continue;
      if (last != member.prototype_key) {
        prototype = std::ranges::binary_search(proved,member.prototype_key,{},
            &PrivateClassDirectUse::prototype_key);
        if (!prototype) {

          prototype = CheckPrototypeKey(file,header,index,creator.offset,*member.prototype_key);
        }
        last = member.prototype_key;
      }
      if (prototype) add(member.creation,member.class_depth);
    }
    const auto key = [](const auto& use) { return std::tuple(use.creation,use.method,use.pc,use.field); };
    std::ranges::sort(bound,[&](auto a, auto b) { return a < b; },key);
    const auto duplicates = std::ranges::unique(bound,[&](auto a, auto b) { return a == b; },key);
    bound.erase(duplicates.begin(),duplicates.end());
    return bound;
  } catch (TreeStructureError) {
    return {};
  }
}

// The normal reaching-cell proof needs an acyclic activation order. When
// input verification found a cycle and a super operand actually depends on
// local cell state, the phase proof owns the receiver's reaching values and
// the initialization transition. This query grants no operand or guard proof.
bool NeedsReceiverPhase(const FunctionInput& input) {
  using namespace analysis;
  const auto& locals = input.Proof().locals;
  if (locals.cells.empty() || !locals.site_order.empty()) return false;

  const auto& method = input.Input();
  bool explicit_super = false;
  for (const auto& instruction : method.instructions) {
    if (std::holds_alternative<SuperForward>(instruction.operation)) return false;
    explicit_super |= std::holds_alternative<SuperRange>(instruction.operation) ||
                      std::holds_alternative<SuperSpread>(instruction.operation);
  }
  if (!explicit_super) return false;

  std::vector<std::uint8_t> seen;
  std::vector<SsaValueId> pending;
  seen.resize(method.ssa.Values().size());
  pending.reserve(seen.size());
  const auto visit = [&](SsaValueId value) {
    if (seen[value.value]) return;
    seen[value.value] = true;
    pending.push_back(value);
  };
  for (const auto& read : method.ssa.AllReads()) {
    const auto& op = method.instructions[read.instruction.value].operation;
    const auto* guard = std::get_if<SuperCheck>(&op);
    if ((guard && guard->kind != SuperCheckKind::kNoop) ||
        (std::holds_alternative<SuperSpread>(op) && read.ordinal == 0))
      visit(read.value);
  }
  const auto read_lookup = std::bit_width(method.ssa.AllReads().size()) + 1;
  const auto phi_lookup = std::bit_width(method.ssa.AllInputs().size()) + 1;
  for (std::size_t i = 0; i < pending.size(); ++i) {
    const auto value = pending[i];
    const auto& origin = method.ssa.Values()[value.value].origin;
    if (std::holds_alternative<PhiValue>(origin)) {
      for (const auto& edge : method.ssa.Inputs(value)) visit(edge.value);
    } else if (const auto* defined = std::get_if<InstructionValue>(&origin)) {
      const auto site = defined->instruction;
      const auto& op = method.instructions[site.value].operation;
      if (std::holds_alternative<LexicalLoad>(op)) {
        const auto access = std::lower_bound(locals.accesses.begin(), locals.accesses.end(), site,
            [](const auto& item, InstructionId id) { return item.instruction < id; });
        if (access != locals.accesses.end() && access->instruction == site &&
            access->kind == LocalAccessKind::kLoad) return true;
      }
      const auto* assignment = std::get_if<ScalarAssignment>(&op);
      const auto* operand = assignment ? std::get_if<ScalarValue>(&assignment->expression) : nullptr;
      if (operand && (std::holds_alternative<Accumulator>(*operand) ||
                      std::holds_alternative<abc::RegisterId>(*operand))) {
        for (const auto& read : method.ssa.Reads(site)) visit(read.value);
      }
    }
  }
  return false;
}
}  // namespace

std::optional<PrivateFieldInitializationError> ProjectInstanceBrand(
    abc::MethodBody& body, abc::ProfileId profile, const abc::FrameLayout& frame,
    const FunctionContext& context, const ClassPrivateInstallation& installation) {
  using Error = PrivateFieldInitializationError;
  const auto* table = installation.Templates();
  const auto& occurrence = context.InitializerSite();
  if (!table || !occurrence || occurrence->kind != ClassInitializerKind::kInstance) return {};
  const auto& window = installation.FieldWindow();
  if (!window || !window->instance_brand || context.Position() != table->initializer ||
      occurrence->creation != installation.Creation()) return Error::kBinding;
  auto result = ProvePrivateFieldInitialization(body, profile, frame, *window, table->depth);
  if (const auto* failure = std::get_if<Error>(&result)) return *failure;
  const auto& proof = std::get<PrivateFieldInitialization>(result);
  if (!proof.brand_before_effects || proof.brand_sites.empty()) return Error::kOrder;
  // The native methods own the brand. Preserve instruction offsets and
  // every value producer; do not erase an ordinary field definition.
  for (auto pc : proof.brand_sites) {
    auto at = std::ranges::lower_bound(body.instructions, pc, {}, &abc::BodyInstruction::offset);
    if (at == body.instructions.end() || at->offset != pc) return Error::kInput;
    const auto size = at->decoded.size;
    at->decoded = {.opcode = abc::Opcode::kNOP, .size = size};
  }
  return {};
}

static std::variant<FileFunction, FunctionFileFailure> ReadFunctionValuesImpl(
    const corpus::AbcFile& file, const abc::Header& header, const abc::MetadataIndex& index,
    abc::MethodPosition position, RouteInputIdentity identity, InputCaptureMode mode, const RecordModuleContext* modules, const FunctionContext* owner,
    const ParentModuleInput* modules_input, FunctionBodyMode body_mode,
    const InheritedModuleInput* inherited, const abc::MethodLookup* lookup,
    std::uint32_t instruction_count_hint, std::span<const analysis::PrivateFieldSite> private_fields,
    PrivateEntryAttempt* private_entry, const ClassPrivateInstallation* private_class,
    const CaptureOccurrence* capture_cut, EntryFrameAttempt* entry_frame) {
  using Error = FunctionFileError;
  try {
    if (!IsSourceContract(identity.contract) || identity.profile != header.profile || identity.abc_version != header.version ||
        identity.file_size != header.file_size) throw Error::kIdentity;
    if (file.Size() != header.file_size || file.CheckReadConsistency()) throw Error::kChanged;
    if (position.value >= index.methods.size() || !index.methods[position.value].code) throw Error::kMethod;
    const auto& method = index.methods[position.value];
    const auto call = abc::ReadCallType(file, header, index, method.annotations);
    if (const auto* error = std::get_if<abc::MetadataError>(&call)) return FunctionFileFailure{*error};
    const auto framed = abc::BuildFrameLayout(method.code->registers, method.code->arguments,
        abc::DecodeCallFlags(std::get<abc::CallType>(call).value));
    if (const auto* error = std::get_if<abc::FrameError>(&framed)) return FunctionFileFailure{*error};
    auto frame = std::get<abc::FrameLayout>(framed);
    abc::MethodBody body;
    std::optional<abc::CodeOffset> delayed_instance_call;
    if (owner && owner->LocalSuperBody()) {
      if (!owner->ClassContext() || frame != owner->ClassContext()->Frame()) throw Error::kIdentity;
      frame = owner->Frame();
      body = *owner->LocalSuperBody();
    } else {
      auto decoded = abc::DecodeMethodBody(file, header.profile, *method.code, instruction_count_hint);
      if (const auto* error = std::get_if<abc::BodyFailure>(&decoded)) return FunctionFileFailure{*error};
      body = std::get<abc::MethodBody>(std::move(decoded));
      analysis::ProjectSkippedBranches(body, frame.locals, frame.registers);
    }
    if (private_class && owner) {
      if (auto error = ProjectInstanceBrand(body, header.profile, frame, *owner, *private_class)) {
        if (*error == PrivateFieldInitializationError::kResourceLimit) throw Error::kResourceLimit;
        if (*error == PrivateFieldInitializationError::kWorkLimit) return FunctionFileFailure{InstanceInitializationError::kWorkLimit};
        throw Error::kIdentity;
      }
    }
    if (ProjectPrivateMethodLoads(body, owner, private_fields) != TemplateProjection::kApplied) throw Error::kIdentity;
    // Exception-transparent rethrow regions are semantically absent; the
    // method then takes the normal route (analysis/transparent_rethrow.h).
    static_cast<void>(analysis::EraseTransparentRethrowRegions(body));
    std::optional<RecordPrefixGap> prefix;
    if (capture_cut) {
      if (body_mode != FunctionBodyMode::kOriginal || !capture_cut->source ||
          capture_cut->source->method != method.offset || !capture_cut->source->pc ||
          capture_cut->source->pc != capture_cut->source->working_pc)
        throw Error::kIdentity;
      prefix = ProjectCapturePrefix(body,header.profile,frame,*capture_cut->source->pc,
          capture_cut->cell.slot);
      if (!prefix) throw Error::kIdentity;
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
            *context->InstanceInitializer(), header.profile);
        if (const auto* error = std::get_if<InstanceInitializationError>(&result)) return FunctionFileFailure{*error};
      } else {
        const auto projected = callable == CallableKind::kBaseConstructor
            ? ProjectInstanceInitialization(body, frame, *context->InstanceInitializer(), header.profile)
            : ProjectDerivedInstanceInitialization(body, frame, *context->InstanceInitializer(),
                header.profile);
        if (const auto* error = std::get_if<InstanceInitializationError>(&projected)) {
          if (*error != InstanceInitializationError::kPrefix || callable != CallableKind::kBaseConstructor ||
              identity.contract != SourceContract::kLanguageSourceV10 || !body.tries.empty() ||
              kSourceResourceFailures != ResourceFailureScope::kExcluded) return FunctionFileFailure{*error};
          const auto ordered = FindOrderedBaseInitialization(body, frame, *context->InstanceInitializer(), header.profile);
          if (const auto* cause = std::get_if<InstanceInitializationError>(&ordered))
            return FunctionFileFailure{*cause};
          const auto position = std::get<std::size_t>(ordered);
          delayed_instance_call = body.instructions[position].offset;
          if (!ApplyBaseInstanceInitialization(body, position))
            return FunctionFileFailure{InstanceInitializationError::kCall};
        }
      }
    }
    std::unique_ptr<CleanupBody> cleanup;
    std::vector<CapturedBaseInitializer> captured_initializers;
    bool module_cleanup = false;
    const bool private_class_entry = body_mode == FunctionBodyMode::kPrivateClassEntry;
    const bool private_creator = body_mode == FunctionBodyMode::kCleanupPrivateCreator;
    if (body_mode == FunctionBodyMode::kCleanupEntry || private_class_entry || private_creator) {
      module_cleanup = !private_creator && modules && modules->OrdinarySynchronous(file, method.owner_offset);
      const bool script_cleanup = modules && GlobalScripts(identity.contract) &&
          modules->GlobalScriptOwner(file, method.owner_offset);
      if (private_creator ? (!owner || owner->IsModuleEntry() || !private_entry || !lookup) :
          (owner || (!module_cleanup && !script_cleanup) || frame.parameters ||
          (private_class_entry && (!module_cleanup || modules_input || inherited)) ||
          method.name != abc::kDefaultEntryMethod)) throw Error::kIdentity;
      const MethodConstants constants(file, header, index, method.offset);
      std::optional<CleanupCaptureContext> captures;
      if ((module_cleanup || private_creator) && lookup) {
        const bool prove_initializer = private_entry && (private_creator || (!modules_input && !inherited)) &&
            kSourceResourceFailures == ResourceFailureScope::kExcluded;
        captures.emplace(constants, *lookup, prove_initializer ? &captured_initializers : nullptr);
      }
      auto projected = CleanupBody::Project(body,header.profile,frame,
          captures ? &*captures : nullptr);
      if (const auto* failure = std::get_if<CleanupFailure>(&projected)) return FunctionFileFailure{*failure};
      auto& checked = std::get<CleanupBody>(projected);
      cleanup = std::make_unique<CleanupBody>(std::move(checked));
    }
    const auto globals = modules && modules->Attributes(file, method.owner_offset) &&
        !modules->ForOwner(file, method.owner_offset) && GlobalScripts(identity.contract)
        ? analysis::GlobalReadValues::kLanguage : analysis::GlobalReadValues::kUnknown;
    const auto module_policy = modules ? modules->ExternalReadPolicy(file, method.owner_offset)
                                      : analysis::ModuleReadPolicy::kExact;
    const auto module_storage = modules ? modules->Storage(file, method.owner_offset) : ModuleStorage::kUnproved;
    const auto verify_input = [&] {
      return FunctionInput::Build(identity,method.offset,method.owner_offset,body,frame,mode,owner,modules_input,globals,inherited,private_fields,module_policy,module_storage);
    };
    const auto try_private_entry = [&]() -> std::optional<decltype(verify_input())> {
      const bool consider_full_entry = private_entry &&
          (private_creator || (module_cleanup && !owner && !modules_input && !inherited)) &&
          !cleanup->Proof().PrivateNames().empty();
      if (!private_class_entry && !consider_full_entry) return std::nullopt;
      // CleanupBody::Project detached only the verified cleanup handlers.
      // Bind the original private-name window before editing any instruction.
      const auto& proof = cleanup->Proof();
      const auto candidates = proof.PrivateNames();
      std::vector<analysis::PrivateInstallationSite> installations;
      installations.reserve(candidates.size());
      std::vector<PrivateEntryInput> entry_input;
      if (consider_full_entry) {
        if (!lookup) return std::nullopt;
        entry_input.reserve(candidates.size());
      }
      for (const auto& candidate : candidates) {
        const auto window = ReadPrivateNameWindow(
            file, header, index, method.offset, candidate);
        const bool bound = window && proof.CapturesPreserve(candidate, *window) &&
            proof.EntryPreserves(candidate, *window) && proof.CapturesKeepNamesPrivate(candidate, *window);
        if (consider_full_entry) {
          if (!bound || !candidate.retained_member || (!window->fields && !window->instance_brand) ||
              (window->methods != 0) != window->instance_brand.has_value())
            return std::nullopt;
          // Carry the creator's constructor binding and private field window
          // to the working class, which owns the final callable-kind check.
          auto signature = ReadPrivateClassSignature(file, header, index, *lookup, method, frame,
              *cleanup, candidate, identity, captured_initializers);
          if (!signature) return std::nullopt;
          entry_input.push_back({candidate.installation, std::move(*signature), *window});
        }
        if (bound) installations.push_back({candidate.installation, candidate.creation});
      }
      if (consider_full_entry) {
        private_entry->input = std::move(entry_input);
        private_entry->selected = true;
      }
      // Explicit probes still diagnose missing premises at their original
      // instructions. Automatic admission requires every private site above.
      return FunctionInputAccess::BuildEntry(identity, method, body, frame, mode, installations,
          owner, modules_input, globals, inherited, private_fields, module_policy,
          private_creator ? module_storage : ModuleStorage::kUnproved);
    };
    auto proven = [&] {
      if (auto candidate = try_private_entry()) return std::move(*candidate);
      return verify_input();
    }();
    // A closure can have the same non-reentrant dispatch as a class
    // member. Keep lexical loads and stores in the projected body and
    // reprove the complete capture input at the original creation site.
    const bool created_function = owner && owner->CreationSite() && !owner->IsSendableFunction() &&
        owner->ModuleDomain() == analysis::ModuleDomain::kOrdinary &&
        (owner->Callable() == CallableKind::kFunction || owner->Callable() == CallableKind::kArrow);
    if (owner && !owner->Concurrent() &&
        (created_function || (owner->ClassContext() && !owner->ClassContext()->Constructor())) &&
        body_mode == FunctionBodyMode::kOriginal && !cleanup && !prefix && !private_class &&
        private_fields.empty() && identity.contract == SourceContract::kLanguageSourceV10) {
      if (const auto* failure = std::get_if<FunctionInputFailure>(&proven)) {
        const auto* proof = std::get_if<analysis::SemanticProofFailure>(&failure->cause);
        if (proof && proof->kind == analysis::SemanticProofError::kInternalValue &&
            ProjectInitialSnapshot(body, frame, proof->pc)) proven = verify_input();
      }
    }
    std::optional<abc::CodeOffset> allocation;
    if (entry_frame && !entry_frame->allocation && modules && !owner && !modules_input && !inherited &&
        !cleanup && !prefix && !private_class && private_fields.empty() && !frame.parameters &&
        body_mode == FunctionBodyMode::kOriginal && !method.code->try_count &&
        identity.contract == SourceContract::kLanguageSourceV10 &&
        kSourceResourceFailures == ResourceFailureScope::kExcluded &&
        method.name == abc::kDefaultEntryMethod && method.owner_offset == modules->record() &&
        module_storage == ModuleStorage::kIsolated && modules->OrdinarySynchronous(file, method.owner_offset)) {
      if (const auto* failure = std::get_if<FunctionInputFailure>(&proven)) {
        const auto* proof = std::get_if<analysis::SemanticProofFailure>(&failure->cause);
        if (proof && proof->kind == analysis::SemanticProofError::kEnvironment) {
          allocation = ProjectInvariantFrame(body, frame.locals, frame.registers);
          if (allocation) {
            auto retry = verify_input();
            if (const auto* rejected = std::get_if<FunctionInputFailure>(&retry))
              return FunctionFileFailure{*rejected};
            proven = std::move(retry);
          }
        }
      }
    }
    // Verify the untouched input first. Only retry a failed environment
    // join, or an irreducible control graph with an import predicate.
    std::optional<std::variant<FunctionValues, FunctionValueFailure>> original;
    if (modules && owner && !owner->IsModuleEntry() && !owner->Concurrent() &&
        identity.contract == SourceContract::kLanguageSourceV10 && !cleanup && !prefix &&
        owner->ModuleDomain() == analysis::ModuleDomain::kOrdinary &&
        method.owner_offset == modules->record() && body.tries.empty() && body.handlers.empty() &&
        std::ranges::any_of(body.instructions, [](const auto& site) {
          const auto load = analysis::LiftModuleLoad(site.decoded);
          const auto* read = std::get_if<analysis::ModuleLoad>(&load);
          return read && analysis::IsEagerExternalValue(*read);
        })) {
      bool retry = false;
      if (const auto* failure = std::get_if<FunctionInputFailure>(&proven)) {
        const auto* proof = std::get_if<analysis::SemanticProofFailure>(&failure->cause);
        retry = proof && proof->kind == analysis::SemanticProofError::kEnvironment;
      } else {
        original = BuildFunctionValues(std::get<FunctionInput>(proven), body, frame);
        if (const auto* values = std::get_if<FunctionValues>(&*original)) {
          const auto loops = BuildLoopForest(values->graph);
          const auto* error = std::get_if<LoopError>(&loops);
          retry = error && *error == LoopError::kIrreducible;
        }
      }
      if (retry && ProjectLocalImportBranch(body, MethodConstants(file, header, index, method.offset), *modules, frame)) {
        original.reset();
        proven = verify_input();
        if (auto* input = std::get_if<FunctionInput>(&proven)) FunctionInputAccess::AssumeLocalImport(*input);
      }
    }
    if (auto* error = std::get_if<FunctionInputFailure>(&proven)) {
      if (auto* failure = std::get_if<analysis::SemanticFailure>(&error->cause);
          module_cleanup && !private_class_entry && (!private_entry || !private_entry->selected) &&
          failure && failure->kind == analysis::SemanticError::kUnprovedPrivateName) {
        const auto* site = cleanup->Proof().PrivateNamesAt(error->working_pc.value_or(failure->pc));
        abc::PrivateClassBuffer templates;
        const auto window = site ? ReadPrivateNameWindow(file,header,index,method.offset,*site,&templates)
                                 : std::nullopt;
        if (window) {
          failure->kind = analysis::SemanticError::kUnprovedPrivateNameLifetime;
          if (!site->module_stores.empty()) {
            failure->kind = analysis::SemanticError::kUnprovedPrivateNameObservers;
            switch (CheckClassPrototypeReads(file,header,index,method.offset,
                cleanup->Proof().PrivateClassUsesAt(site->class_site))) {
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
          prefix = ProjectRecordPrefix(body,*cleanup,*site);
          if (prefix) {
            prefix->private_slots_preserved_by_captures = cleanup->Proof().CapturesPreserve(*site, *window);
            prefix->private_slots_preserved_by_entry = cleanup->Proof().EntryPreserves(*site, *window);
            if (prefix->private_slots_preserved_by_captures && prefix->private_slots_preserved_by_entry &&
                cleanup->Proof().CapturesKeepNamesPrivate(*site,*window))
              prefix->private_installation = analysis::PrivateInstallationSite{site->installation, site->creation};
            // Template placement and arity do not depend on the constructor
            // being printable. Publish them separately from executable bodies.
            if (lookup && window->methods && prefix->private_slots_preserved_by_captures &&
                prefix->private_slots_preserved_by_entry &&
                cleanup->Proof().CapturesKeepNamesPrivate(*site,*window,
                    EnvironmentCleanup::PrivateReadPurpose::kSignature))
              prefix->private_methods = PrivateSignatures(file,header,index,*lookup,method,templates,*window);
          }
          if (prefix && lookup && site->retained_member &&
              failure->kind == analysis::SemanticError::kUnprovedPrivateNameMemberLifetimes) {
            auto fields = ReadPrivateFieldInitialization(file, header, index, *lookup, method,
                *site->retained_member, *window);
            if (fields) {
              prefix->verified_private_fields = fields->order.size();
              auto declarations = std::move(fields->declarations);
              fields.reset();
              if (auto call = ReadPrivateInitializerCall(file, header, index, *lookup, method, *site, identity)) {
                prefix->verified_private_initializer_call = call->pc;
                if (prefix->private_installation || !prefix->private_methods.empty())
                  prefix->class_signature = std::move(call->signature);
              }
              if ((prefix->private_installation || prefix->class_signature) && prefix->verified_private_initializer_call && !declarations.empty()) {
                prefix->private_field_declarations = std::move(declarations);
              }
            }
          }
          if (prefix && (prefix->private_installation || prefix->class_signature) &&
              failure->kind == analysis::SemanticError::kUnprovedPrivateNameMemberLifetimes) {
            auto bound = BindPrivateFields(file,header,index,method,cleanup->Proof(),*site,*window,
                prefix->private_methods);
            if (!prefix->private_methods.empty() && prefix->verified_private_fields)
              prefix->template_window = *window;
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
    const bool check_receiver = body_mode == FunctionBodyMode::kSelectReceiverPhase ||
        (private_creator && owner->Callable() == CallableKind::kDerivedConstructor &&
         owner->ClassContext() && !owner->ClassContext()->InstanceInitializer());
    if (check_receiver &&
        NeedsReceiverPhase(input))
      return FunctionFileFailure{Error::kPhasedReceiver};
    auto prepared = original ? std::move(*original) : BuildFunctionValues(input, body, frame);
    if (const auto* error = std::get_if<FunctionValueFailure>(&prepared)) return FunctionFileFailure{*error};
    auto values = std::get<FunctionValues>(std::move(prepared));
    const auto& graph = values.graph;
    std::optional<ModuleReads> module_reads;
    if (modules) {
      if (modules->record() != method.owner_offset) throw Error::kIdentity;
      const auto module = modules->ForOwner(file, method.owner_offset);
      auto resolved = ResolveRecordModuleReads(file, header, module.get(), graph, identity.contract, *modules);
      if (const auto* error = std::get_if<ModuleReadFailure>(&resolved)) return FunctionFileFailure{*error};
      module_reads = std::get<ModuleReads>(std::move(resolved));
    }
    std::unique_ptr<RecordPrefixGap> gap;
    if (prefix) {
      gap = std::make_unique<RecordPrefixGap>(std::move(*prefix));
    }
    if (file.CheckReadConsistency()) throw Error::kChanged;
    if (allocation) entry_frame->allocation = allocation;
    return FileFunction{std::move(body), frame, std::move(input), std::move(values),
        std::move(module_reads), {}, std::move(cleanup), {}, {}, std::move(gap), {}, delayed_instance_call};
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
    abc::MethodPosition position, RouteInputIdentity identity, InputCaptureMode mode, const RecordModuleContext* modules, const FunctionContext* owner,
    const ParentModuleInput* modules_input, FunctionBodyMode body_mode,
    const InheritedModuleInput* inherited, const abc::MethodLookup* lookup,
    std::uint32_t instruction_count_hint, std::span<const analysis::PrivateFieldSite> private_fields,
    PrivateEntryAttempt* private_entry, const ClassPrivateInstallation* private_class, EntryFrameAttempt* entry_frame) {
  return ReadFunctionValuesImpl(file,header,index,position,identity,mode,modules,owner,modules_input,
      body_mode,inherited,lookup,instruction_count_hint,private_fields,private_entry,private_class,nullptr,entry_frame);
}

std::variant<FileFunction, FunctionFileFailure> ReadFunctionCapturePrefix(
    const corpus::AbcFile& file, const abc::Header& header, const abc::MetadataIndex& index,
    abc::MethodPosition position, RouteInputIdentity identity,
    const RecordModuleContext* modules, const FunctionContext& owner, const ParentModuleInput* modules_input,
    const InheritedModuleInput* inherited, const abc::MethodLookup& lookup,
    std::uint32_t instruction_count_hint, const CaptureOccurrence& cut) {
  return ReadFunctionValuesImpl(file,header,index,position,identity,InputCaptureMode::kConditional,modules,&owner,modules_input,FunctionBodyMode::kOriginal,inherited,&lookup,
      instruction_count_hint,{},nullptr,nullptr,&cut,nullptr);
}

std::variant<std::shared_ptr<const ClassPrivateInstallations>, ClassInitializerError>
ReadClassPrivateInstallations(const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    const FileFunction& function,
    std::span<const PrivateEntryInput> entry_input) {
  using Error = ClassInitializerError;
  if (!function.cleanup || function.record_prefix_gap) return Error::kInput;
  return BindPrivateNames(file, header, index, lookup, ClassCreator{function}, function.frame,
      *function.cleanup, entry_input);
}

std::optional<RetainedPrivateNames> PrepareRetainedPrivateNames(const corpus::AbcFile& file,
    const abc::Header& header, const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    const abc::MethodInfo& method, const abc::MethodBody& body, const abc::FrameLayout& frame) {
  const MethodConstants constants(file, header, index, method.offset);
  std::vector<CapturedBaseInitializer> initializers;
  const CleanupCaptureContext captures{constants, lookup,
      kSourceResourceFailures == ResourceFailureScope::kExcluded ? &initializers : nullptr};
  auto built = EnvironmentCleanup::Build(body, header.profile, frame, &captures, HandlerUse::kRetain);
  auto* proof = std::get_if<EnvironmentCleanup>(&built);
  if (!proof || proof->PrivateNames().empty()) return {};
  std::vector<analysis::PrivateInstallationSite> sites;
  for (const auto& candidate : proof->PrivateNames()) {
    const auto window = ReadPrivateNameWindow(file, header, index, method.offset, candidate);
    if (!window || !candidate.retained_member || (!window->fields && !window->instance_brand) ||
        !proof->CapturesPreserve(candidate, *window) || !proof->EntryPreserves(candidate, *window) ||
        !proof->CapturesKeepNamesPrivate(candidate, *window)) return {};
    sites.push_back({candidate.installation, candidate.creation});
  }
  return RetainedPrivateNames{CleanupBody::Retain(body, std::move(*proof)), std::move(sites)};
}

std::variant<std::shared_ptr<const ClassPrivateInstallations>, ClassInitializerError>
BindPrivateNames(const corpus::AbcFile& file, const abc::Header& header, const abc::MetadataIndex& index,
    const abc::MethodLookup& lookup, const ClassCreator& creator, const abc::FrameLayout& frame,
    const CleanupBody& cleanup, std::span<const PrivateEntryInput> entry_input) {
  using Error = ClassInitializerError;
  const auto candidates = cleanup.Proof().PrivateNames();
  if (candidates.empty()) return std::shared_ptr<const ClassPrivateInstallations>{};
  if (!entry_input.empty() && entry_input.size() != candidates.size()) return Error::kInput;

  const auto position = lookup.Find(creator.Method());
  if (!position || position->value >= index.methods.size()) return Error::kInput;
  const auto& method = index.methods[position->value];
  if (method.offset != creator.Method() || method.owner_offset != creator.Record() ||
      file.CheckReadConsistency()) return Error::kInput;
  try {
    auto result = std::make_shared<ClassPrivateInstallations>();
    result->sites.reserve(candidates.size());
    const auto& graph = creator.Graph();
    const auto at = [&](abc::CodeOffset pc) -> std::optional<analysis::OpId> {
      const auto site = creator.FindSite(pc);
      return site && site->value < graph.input.sites.size() ? graph.input.sites[site->value] : std::nullopt;
    };
    for (std::size_t i = 0; i < candidates.size(); ++i) {
      const auto& site = candidates[i];
      if (!site.retained_member) return Error::kInput;
      const auto installation = at(site.installation);
      const auto creation = at(site.class_site);
      const auto store = at(site.retained_member->store);
      if (!installation || !creation || !store) return Error::kInput;
      std::optional<PrivateEntryInput> standalone;
      abc::PrivateClassBuffer templates;
      if (entry_input.empty()) {
        auto signature = ReadPrivateClassSignature(file, header, index, lookup, method, frame,
            cleanup, site, creator.Identity());
        if (!signature) return Error::kInput;
        const auto window = ReadPrivateNameWindow(file, header, index, method.offset, site, &templates);
        if (!window) return Error::kInput;
        standalone.emplace(site.installation, std::move(*signature), *window);
      }
      const auto& raw = standalone ? *standalone : entry_input[i];
      if (raw.installation != site.installation || raw.signature.ClassSite() != site.class_site ||
          !raw.signature.Matches(creator.Identity(), method.offset, raw.signature.ConstructorMethod()))
        return Error::kInput;
      const analysis::PrivateInstallationSite witness{site.installation, site.creation};
      auto bound = ClassPrivateInstallation::Bind(graph, {*creation, *store, *installation,
          cleanup, raw.signature, witness, header.profile, frame});
      if (const auto* error = std::get_if<Error>(&bound)) return *error;
      auto& fact = std::get<ClassPrivateInstallation>(bound);
      ClassPrivateInstallationAccess::SetWindow(fact, raw.window);
      if (raw.window.methods) {
        if (!standalone) {
          const auto checked = ReadPrivateNameWindow(file, header, index, method.offset, site, &templates);
          if (!checked || checked->first != raw.window.first || checked->fields != raw.window.fields ||
              checked->methods != raw.window.methods || checked->instance_brand != raw.window.instance_brand)
            return Error::kInput;
        }
        if (!raw.window.instance_brand || templates.instance_methods != raw.window.methods ||
            !std::holds_alternative<BaseInitializationCall>(raw.signature.Initializer())) return Error::kInput;
        auto signatures = PrivateSignatures(file, header, index, lookup, method, templates, raw.window, true);
        const auto initializer = ResolvePrivateMethod(file, header, index, lookup, method, site.retained_member->method);
        if (!initializer || signatures.size() != raw.window.methods ||
            std::ranges::any_of(signatures, [](const auto& signature) {
              return signature.kind != abc::ClassMethodKind::kOrdinary;
            })) return Error::kInput;
        ClassPrivateInstallationAccess::SetTemplates(fact,
            {*initializer, site.retained_member->class_depth, std::move(signatures)});
      }
      result->sites.push_back(std::move(fact));
    }
    std::sort(result->sites.begin(), result->sites.end(), [&](const auto& a, const auto& b) {
      return a.Creation() < b.Creation();
    });
    if (file.CheckReadConsistency()) return Error::kInput;
    return std::shared_ptr<const ClassPrivateInstallations>(std::move(result));
  } catch (TreeStructureError error) {
    return error == TreeStructureError::kWorkLimit ? Error::kWorkLimit : Error::kResourceLimit;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace abcd::source

// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "module_capture_prefix.h"
#include "object_buffer.h"
#include "abcd/corpus/abc_file.h"
#include "scope_facts.h"
#include "../analysis/copy_observations.h"
#include "function_context.h"
#include "member_definitions.h"
#include "../analysis/value_edits.h"

#include <algorithm>
#include <bit>
#include <limits>
#include <tuple>

namespace abcd::source {
namespace {
// Follow only a sole, dominating local definition. The surrounding prefix
// proof excludes any publication of closures that could write the cell.
std::optional<analysis::InstructionId> SingleLocalStore(const analysis::SemanticMethod& method,
    const analysis::LocalAccessPlan& locals, analysis::InstructionId load) {
  using namespace analysis;
  const auto access = std::lower_bound(locals.accesses.begin(), locals.accesses.end(), load,
      [](const auto& a, auto id) { return a.instruction < id; });
  if (access == locals.accesses.end() || access->instruction != load || access->kind != LocalAccessKind::kLoad)
    return {};
  const auto store = std::lower_bound(locals.stores.begin(), locals.stores.end(), access->cell.value,
      [](const auto& s, auto cell) { return s.cell.value < cell; });
  if (store == locals.stores.end() || store->cell.value != access->cell.value || store->instruction >= load ||
      (std::next(store) != locals.stores.end() && std::next(store)->cell.value == access->cell.value)) return {};
  const auto& blocks = method.flow.blocks;
  const auto end = std::upper_bound(blocks.begin(), blocks.end(), load.value,
      [](auto id, const auto& block) { return id < block.first_instruction; });
  if (end == blocks.begin()) return {};
  const BlockId block{static_cast<std::uint32_t>(end - blocks.begin() - 1)};
  if (locals.InitializationBefore(access->cell, block, load) != store->instruction) return {};
  return store->instruction;
}
// A parameter default can branch and invoke getters before the first
// initializing store. A getter may re-enter user code, but cannot observe
// this activation if its receiver is external and every closure is still
// confined to registers or fresh local cells.
std::optional<analysis::InstructionId> PrivateInitializationPrefix(const analysis::SemanticMethod& method,
    const analysis::LocalAccessPlan& locals, analysis::LocalCellId cell,
    analysis::InstructionId creation, analysis::InstructionId allocation,
    const MethodConstants* constants = nullptr) {
  using namespace analysis;
  // A literal default may be cached in a register before the environment
  // is pushed. Admit only nonthrowing scalar moves in the entry block.
  if (locals.block_entries.empty() || method.flow.blocks.empty() || allocation >= creation ||
      allocation.value >= method.instructions.size() ||
      allocation.value >= method.flow.blocks.front().instruction_count ||
      !std::holds_alternative<PushEnvironment>(method.instructions[allocation.value].operation)) return {};
  for (std::uint32_t i = 0; i < allocation.value; ++i) {
    const auto& instruction = method.instructions[i];
    const auto* move = std::get_if<ScalarAssignment>(&instruction.operation);
    if (!move || !std::holds_alternative<ScalarValue>(move->expression) ||
        instruction.effects.normal != LanguageEffect::kNone ||
        instruction.effects.before_throw != LanguageEffect::kNone ||
        instruction.effects.exceptional != ExceptionalCompletion::kImpossible) return {};
  }
  const auto init = std::lower_bound(locals.initializations.begin(), locals.initializations.end(), cell.value,
      [](const auto& row, auto id) { return row.cell.value < id; });
  if (init == locals.initializations.end() || init->cell.value != cell.value || init->store <= creation ||
      init->block.value >= method.flow.blocks.size() || init->store.value >= method.instructions.size()) return {};
  // Every normal path must enter the store block. Reject backward edges,
  // bypasses and early exits. A throwing getter unwinds this private frame.
  for (std::uint32_t b = 0; b < init->block.value; ++b) {
    const auto& block = method.flow.blocks[b];
    if (!block.successor_count) return {};
    for (unsigned i = 0; i < block.successor_count; ++i) {
      const auto target = block.successors[i].target.value;
      if (target <= b || target > init->block.value) return {};
    }
  }
  // On the forward-only prefix, a getter or call cannot receive an object
  // created with this lexical environment. Follow all copies and phi arms
  // once, including callee and arguments. A previously checked getter or call
  // can only return an external value: no earlier operation published a
  // closure or wrote to foreign storage. Local loads need a unique definition.
  std::vector<bool> checked;
  std::vector<SsaValueId> pending;
  const auto external_inputs = [&](InstructionId site) {
    const auto reads = method.ssa.Reads(site);
    if (reads.empty()) return false;
    if (checked.empty()) checked.resize(method.ssa.ValueCount());
    for (const auto& read : reads) pending.push_back(read.value);
    while (!pending.empty()) {
      const auto id = pending.back();
      pending.pop_back();
      if (checked[id.value]) continue;
      checked[id.value] = true;
      const auto& value = method.ssa.ValueAt(id.value);
      if (std::holds_alternative<MethodEntry>(value.origin)) continue;
      if (std::holds_alternative<PhiValue>(value.origin)) {
        const auto inputs = method.ssa.Inputs(id);
        if (inputs.empty()) return false;
        for (const auto& input : inputs) pending.push_back(input.value);
        continue;
      }
      const auto* definition = std::get_if<InstructionValue>(&value.origin);
      if (!definition || definition->instruction >= site) return false;
      const auto from = definition->instruction;
      const auto& producer = method.instructions[from.value].operation;
      if (const auto* load = std::get_if<LexicalLoad>(&producer); load && load->address.depth.value) continue;
      if (std::holds_alternative<LexicalLoad>(producer)) {
        const auto store = SingleLocalStore(method, locals, from);
        if (!store) return false;
        const auto reads = method.ssa.Reads(*store);
        if (reads.size() != 1) return false;
        pending.push_back(reads.front().value);
        continue;
      }
      if (constants && (std::holds_alternative<BufferedObjectCreation>(producer) ||
                        std::holds_alternative<StringLoad>(producer))) continue;
      if (std::holds_alternative<GlobalObjectLoad>(producer) ||
          std::holds_alternative<GlobalAccess>(producer) ||
          std::holds_alternative<EmptyObjectCreation>(producer) ||
          std::holds_alternative<OrdinaryCall>(producer) ||
          std::holds_alternative<NamedRead>(producer)) continue;
      const auto* move = std::get_if<ScalarAssignment>(&producer);
      if (!move || !std::holds_alternative<ScalarValue>(move->expression)) return false;
      for (const auto& source : method.ssa.Reads(from)) pending.push_back(source.value);
    }
    return true;
  };
  std::optional<InstructionId> data;
  for (std::uint32_t i = allocation.value + 1; i < init->store.value; ++i) {
    const auto& instruction = method.instructions[i];
    const auto& op = instruction.operation;
    if (const auto* write = std::get_if<LexicalStore>(&op)) {
      if (write->address.depth.value != 0) return {};
    } else if (const auto* function = std::get_if<FunctionCreation>(&op)) {
      if (function->kind != CreationKind::kFunction) return {};
    } else if (const auto* buffer = std::get_if<BufferedObjectCreation>(&op)) {
      if (!constants) return {};
      const auto read = ReadObjectBuffer(*buffer, instruction.origin.value_or(instruction.pc),
          *constants, ObjectBufferMode::kData);
      if (const auto* error = std::get_if<BodyEmitFailure>(&read)) {
        if (error->kind == BodyEmitError::kResourceLimit) throw ModulePrefixError::kResourceLimit;
        if (error->kind == BodyEmitError::kWorkLimit) throw ModulePrefixError::kWorkLimit;
        return {};
      }
      data = InstructionId{i};
    } else if (const auto* own = std::get_if<OwnWrite>(&op)) {
      // DEFINEPROPERTYBYNAME reads object then accumulator. Accept only
      // a direct save of the proven literal, never a setter or a computed key.
      const auto reads = method.ssa.Reads({i});
      if (!data || own->kind != OwnWriteKind::kDefineField ||
          own->name_setting != PropertyNameSetting::kNone || reads.size() != 2) return {};
      const auto value = method.ssa.ValueAt(reads.front().value.value);
      const auto* save = std::get_if<InstructionValue>(&value.origin);
      if (!save || save->instruction.value != data->value + 1 ||
          save->instruction.value >= i)
        return {};
      const auto* move = std::get_if<ScalarAssignment>(&method.instructions[save->instruction.value].operation);
      if (!move || !std::holds_alternative<ScalarValue>(move->expression)) return {};
      const auto source = method.ssa.Reads(save->instruction);
      if (source.size() != 1 || method.ssa.Write(*data) != source.front().value || !external_inputs({i}))
        return {};
    } else if (std::holds_alternative<NamedRead>(op) || std::holds_alternative<ConstructorCall>(op) ||
               std::holds_alternative<OrdinaryCall>(op) || std::holds_alternative<ReceiverCall>(op)) {
      if (!external_inputs({i})) return {};
    } else if (const auto* global = std::get_if<GlobalAccess>(&op)) {
      if (global->operation != GlobalOp::kReadName && global->operation != GlobalOp::kReadVar) return {};
    } else if (!std::holds_alternative<EmptyObjectCreation>(op) &&
               !std::holds_alternative<StringLoad>(op) &&
               !std::holds_alternative<LexicalLoad>(op) &&
               !std::holds_alternative<GlobalObjectLoad>(op) &&
               !std::holds_alternative<BranchOperation>(op) && !std::holds_alternative<JumpOperation>(op) &&
               !(std::holds_alternative<ScalarAssignment>(op) &&
                 instruction.effects.normal == LanguageEffect::kNone &&
                 instruction.effects.before_throw == LanguageEffect::kNone))
      return {};
  }
  if (constants && !data) return {};
  return init->store;
}
// The class projection independently validates the prototype spelling,
// installation descriptors and the method's unique consumer. Require one
// uninterrupted private installation interval through the class store.
// A computed key, call, publication or handler would need a different proof.
std::optional<analysis::InstructionId> ClassMethodPublication(
    const analysis::ValueProgram& graph, analysis::OpId method,
    std::span<const MemberDefinitionSite> definitions) {
  using namespace analysis;
  if (!graph.phases.empty() || definitions.empty()) return {};
  const auto owner = std::ranges::find_if(definitions, [&](const auto& member) {
    for (const auto& item : member.Methods()) if (item.operation == method) return true;
    return false;
  });
  if (owner == definitions.end()) return {};
  const auto& creation = graph.ops[owner->creation.value];
  if (!creation.result || !std::holds_alternative<ValueClassCreation>(creation.operation) ||
      creation.block != graph.ops[method.value].block) return {};
  const auto& block = graph.blocks[creation.block.value];
  const auto end = block.first_op.value + block.op_count;
  const auto first = owner->creation.value + 1;
  if (first > method.value || method.value >= end || end > graph.ops.size()) return {};
  std::vector<bool> installation(end - first);
  const auto mark = [&](OpId id) {
    if (id.value >= first && id.value < end) installation[id.value - first] = true;
  };
  for (const auto& member : definitions) {
    if (member.creation != owner->creation || !std::holds_alternative<abc::PoolIndex>(member.key)) continue;
    mark(member.definition);
    if (member.prototype) mark(*member.prototype);
    for (const auto& item : member.Methods()) if (item.operation) mark(*item.operation);
  }
  for (auto i = first; i < end; ++i) {
    const auto& op = graph.ops[i];
    if (op.life != ValueLife::kLive || installation[i - first] ||
        std::holds_alternative<ValueCopy>(op.operation) ||
        std::holds_alternative<ValueString>(op.operation)) continue;
    if (i <= owner->definition.value || !std::holds_alternative<ValueLexicalStore>(op.operation) ||
        op.use_count != 1) return {};
    const auto* stored = std::get_if<ValueId>(&graph.uses[op.first_use.value].operand);
    if (!stored || CopyRoot(graph, *stored) != *creation.result) return {};
    const auto& origin = graph.origins[op.origin.value];
    if (origin.disposition != OriginDisposition::kRetained || origin.site.value >= graph.input.sites.size() ||
        graph.input.sites[origin.site.value] != OpId{i}) return {};
    return InstructionId{origin.site.value};
  }
  return {};
}
// A fresh closure and a sibling initializer can be constructed together.
// Until the first lexical Commit only register copies may separate the
// creations. A handler edge could expose the saved closure before that
// Commit, so follow only uninterrupted normal execution.
std::optional<analysis::InstructionId> PrivateSiblingStore(const ExceptionScopeFacts& facts,
    analysis::InstructionId site) {
  using namespace analysis;
  const auto& flow = facts.flow;
  auto node = facts.before;
  bool sibling = false;
  while (node.value < flow.nodes.size()) {
    const auto& step = flow.nodes[node.value];
    if (step.phase == ExceptionPhase::kCatch || step.instruction.value >= flow.instructions.size()) return {};
    if (step.phase == ExceptionPhase::kBefore && step.instruction != site) {
      const auto& operation = flow.instructions[step.instruction.value].operation;
      if (const auto* copy = std::get_if<ScalarAssignment>(&operation)) {
        if (!std::holds_alternative<ScalarValue>(copy->expression)) return {};
      } else if (const auto* other = std::get_if<FunctionCreation>(&operation)) {
        if (sibling || other->kind != CreationKind::kFunction) return {};
        sibling = true;
      } else if (!sibling || !std::holds_alternative<LexicalStore>(operation)) return {};
    }
    if (step.phase == ExceptionPhase::kCommit &&
        std::holds_alternative<LexicalStore>(flow.instructions[step.instruction.value].operation))
      return step.instruction;
    if (step.successor_count != 1 || step.successors[0].kind == ExceptionArcKind::kException ||
        step.successors[0].target <= node) return {};
    node = step.successors[0].target;
  }
  return {};
}
}  // namespace
std::variant<bool, ModulePrefixError> ModuleCapturePrefix::ExtendData(
    const FunctionInput& input, const MethodConstants& constants, analysis::InstructionId site,
    analysis::CapturedSlot capture, std::optional<ModuleCapturePrefix>& prefix, DataFile& source) {
  using namespace analysis;
  const auto& method = input.Input();
  const auto& locals = input.Proof().locals;
  if (capture.depth.value || constants.method != input.Method() ||
      &source.file_ != &constants.file || source.file_.Size() != input.Identity().file_size ||
      constants.header.file_size != input.Identity().file_size ||
      constants.header.profile != input.Identity().profile || constants.header.version != input.Identity().abc_version ||
      input.Proof().closure_writes != ClosureWrites::kLanguage ||
      site.value >= method.instructions.size() ||
      !std::holds_alternative<FunctionCreation>(method.instructions[site.value].operation)) return false;
  const auto& environments = input.Proof().environments;
  if (site.value >= environments.before.size() || !environments.before[site.value]) return false;
  const auto resolved = environments.environments.ResolveCapture(
      *environments.before[site.value], capture.depth, capture.slot);
  const auto* binding = std::get_if<LexicalBinding>(&resolved);
  const auto* owner = binding ? std::get_if<EnvironmentId>(&binding->environment) : nullptr;
  if (!owner || owner->value >= locals.allocations.size() ||
      locals.allocations[owner->value] != InstructionId{0}) return false;
  const auto found = std::find_if(locals.cells.begin(), locals.cells.end(), [&](const LocalCell& cell) {
    return cell.slot == binding->slot && cell.environment == *owner;
  });
  if (found == locals.cells.end()) return false;
  const LocalCellId id{static_cast<std::uint32_t>(found - locals.cells.begin())};
  if (prefix && (prefix->For(input).size() != locals.cells.size() || prefix->prefixes_[id.value])) return false;
  try {
    if (constants.file.CheckReadConsistency()) return ModulePrefixError::kChanged;
    const auto store = PrivateInitializationPrefix(method, locals, id, site, {0}, &constants);
    if (constants.file.CheckReadConsistency()) return ModulePrefixError::kChanged;
    if (!store) return false;
    // Only hash after the candidate has proved all local obligations. A
    // same-sized unrelated file can have an identical method offset.
    if (!source.hash_) {
      const auto fingerprint = source.file_.Fingerprint();
      if (const auto* error = std::get_if<corpus::FileError>(&fingerprint))
        return *error == corpus::FileError::kChanged ? ModulePrefixError::kChanged : ModulePrefixError::kRead;
      source.hash_ = std::get<corpus::FileFingerprint>(fingerprint).sha256;
    }
    if (*source.hash_ != input.Identity().file_hash) return false;
    if (!prefix) {
      ModuleCapturePrefix result;
      result.identity_ = input.Identity();
      result.method_ = input.Method();
      result.instructions_ = method.instructions.data();
      result.cells_ = locals.cells.data();
      result.prefixes_.resize(locals.cells.size());
      prefix = std::move(result);
    }
    prefix->prefixes_[id.value] = LocalAccessPlan::UnexposedInitialization{{0}, *store};
    return true;
  } catch (ModulePrefixError error) { return error; }
}

bool ClosurePublication::Initializes(const analysis::LocalAccessPlan& locals,
    analysis::InstructionId site, analysis::LocalCellId cell) const {
  if (site != creation_) return false;
  auto store = store_;
  if (!store && graph_ && !definitions_.empty()) {
    const auto id = graph_->input.sites[site.value];
    if (id) store = ClassMethodPublication(*graph_, *id, definitions_);
  }
  if (!store) return false;
  const auto key = std::pair{cell.value, store->value};
  const auto found = std::lower_bound(locals.stores.begin(), locals.stores.end(), key,
      [](const auto& row, auto target) { return std::pair{row.cell.value, row.instruction.value} < target; });
  return found != locals.stores.end() && found->cell.value == cell.value && found->instruction == *store;
}

std::optional<analysis::InstructionId> ClosurePublication::UniqueStore(
    const analysis::ValueProgram& graph, analysis::ValueId value) {
  using namespace analysis;
  std::optional<InstructionId> store;
  bool private_value = true;
  auto checked = VisitCopyObservations(graph, value, [&](UseId, const OperandUse& use) {
    const auto* owner = std::get_if<OpId>(&use.owner);
    if (!owner || use.role != OperandRole::kStoredValue ||
        !std::holds_alternative<ValueLexicalStore>(graph.ops[owner->value].operation)) {
      private_value = false;
      return;
    }
    const auto& origin = graph.origins[graph.ops[owner->value].origin.value];
    if (origin.disposition != OriginDisposition::kRetained || origin.site.value >= graph.input.sites.size() ||
        graph.input.sites[origin.site.value] != *owner || (store && store->value != origin.site.value))
      private_value = false;
    store = InstructionId{origin.site.value};
  });
  if (std::holds_alternative<ValueSimplifyError>(checked)) throw std::bad_alloc{};
  return private_value ? store : std::nullopt;
}

ScopeFacts ScopeFacts::ForCreation(const analysis::ValueProgram& graph, analysis::InstructionId site,
    std::span<const MemberDefinitionSite> definitions) const {
  using namespace analysis;
  auto result = *this;
  result.publication_ = {};
  if (Writes() != ClosureWrites::kLanguage || site.value >= graph.input.sites.size()) return result;
  const auto id = graph.input.sites[site.value];
  if (!id || id->value >= graph.ops.size()) return result;
  const auto& op = graph.ops[id->value];
  const auto* creation = std::get_if<ValueFunctionCreation>(&op.operation);
  if (!creation || op.life != ValueLife::kLive || !op.result) return result;
  if (creation->kind == CreationKind::kMethod) {
    result.publication_.creation_ = site;
    result.publication_.graph_ = &graph;
    result.publication_.definitions_ = definitions;
    return result;
  }
  if (creation->kind != CreationKind::kFunction) return result;
  // The new closure cannot run until its first publication. If every copy
  // ends at the same lexical store, that Commit initializes the captured
  // binding before any invocation. A phi, call or foreign escape invalidates
  // this proof. SSA availability prevents a renewed allocation between the
  // dominating creation and its store to that same local environment.
  if (const auto store = ClosurePublication::UniqueStore(graph, *op.result)) {
    result.publication_.creation_ = site;
    result.publication_.store_ = store;
  } else if (const auto* phases = std::get_if<ExceptionScopeFacts>(&input_)) {
    result.publication_.creation_ = site;
    result.publication_.store_ = PrivateSiblingStore(*phases, site);
  }
  return result;
}

bool NormalScopeFacts::Matches(analysis::InstructionId site,
    const analysis::CreationBinding& creation) const {
  const auto* ordinary = std::get_if<analysis::OrdinaryCapture>(&creation.capture);
  if (site.value >= method_.instructions.size()) return false;
  return CreatesBinding(method_.instructions[site.value].operation, creation) &&
      site.value < environments_.before.size() && environments_.before[site.value] &&
      method_.instructions[site.value].pc == creation.offset &&
      (!ordinary || *environments_.before[site.value] == ordinary->environment);
}
bool NormalScopeFacts::Matches(analysis::InstructionId site, const ClassCaptureSite& creation) const {
  if (site.value >= method_.instructions.size()) return false;
  const auto& instruction = method_.instructions[site.value];
  const auto* klass = creation.owner.ClassContext();
  if (!klass || (!klass->TemplateSite() && !CaptureClassCreation(creation))) return false;
  return creation.owner.Occurrence().MatchesCreation(instruction) && instruction.pc == CapturePc(creation) &&
      site.value < environments_.before.size() && environments_.before[site.value] &&
      *environments_.before[site.value] == creation.environment;
}
std::variant<CaptureCell, ScopeError> NormalScopeFacts::Rebase(
    analysis::InstructionId creation, analysis::CapturedSlot capture,
    analysis::CaptureDomain requirement, std::optional<analysis::InstructionId>* deferred,
    const ClosurePublication* publication) const {
  using Error = ScopeError;
  if (deferred) deferred->reset();
  switch (requirement) {
    case analysis::CaptureDomain::kLanguage:
    case analysis::CaptureDomain::kDefined:
    case analysis::CaptureDomain::kGuarded:
    case analysis::CaptureDomain::kSourceAccess: break;
    default: return Error::kDomain;
  }
  // Guarded weakens only the initialization premise; every Language proof
  // below applies to it unchanged.
  const bool language = requirement != analysis::CaptureDomain::kDefined;
  const auto instruction = creation.value;
  if (instruction >= method_.instructions.size() || instruction >= environments_.before.size() ||
      !environments_.before[instruction]) return Error::kSite;
  const auto resolved = environments_.environments.ResolveCapture(
      *environments_.before[instruction], capture.depth, capture.slot);
  const auto* binding = std::get_if<analysis::LexicalBinding>(&resolved);
  if (!binding) return std::get<analysis::EnvironmentError>(resolved) == analysis::EnvironmentError::kSlotRange
      ? Error::kSlotRange : Error::kEnvironment;
  if (const auto* depth = std::get_if<analysis::CapturedDepth>(&binding->environment))
    return CaptureCell{analysis::CapturedSlot{*depth, binding->slot}};
  const auto* environment = std::get_if<analysis::EnvironmentId>(&binding->environment);
  if (!environment || environment->value >= locals_.allocations.size()) return Error::kCell;
  const analysis::LocalCell cell{*environment, binding->slot};
  const auto key = [](auto item) { return std::tuple(item.environment.value, item.slot.value); };
  const auto found = std::lower_bound(locals_.cells.begin(), locals_.cells.end(), cell,
      [&](auto a, auto b) { return key(a) < key(b); });
  if (found == locals_.cells.end() || key(*found) != key(cell)) return Error::kCell;
  const auto id = static_cast<std::uint32_t>(found - locals_.cells.begin());
  auto store = std::lower_bound(locals_.stores.begin(), locals_.stores.end(), std::tuple(id, instruction),
      [](auto item, auto target) { return std::tuple(item.cell.value, item.instruction.value) < target; });
  const bool prior_store = store != locals_.stores.begin() && (--store)->cell.value == id;
  const auto& blocks = method_.flow.blocks;
  auto block = std::upper_bound(blocks.begin(), blocks.end(), instruction,
      [](auto target, const auto& item) { return target < item.first_instruction; });
  if (block == blocks.begin()) return Error::kSite;
  --block;
  const auto allocation = locals_.allocations[environment->value];
  bool initialized = prior_store && allocation && allocation->value >= block->first_instruction &&
      allocation->value < store->instruction.value && store->instruction.value >= block->first_instruction;
  const auto block_id = static_cast<std::size_t>(block - blocks.begin());
  if (!initialized) initialized = locals_.InitializationBefore(
      {id}, {static_cast<std::uint32_t>(block_id)}, creation).has_value();
  // A fresh cell may be captured before initialization when the original
  // allocation-to-store prefix proves no observer/escape. This discharges the
  // child's eventual Language reads, not a value at the creation site. Defined
  // requirements and unknown transitive writes retain the strict old rule.
  if (!initialized && language && writes_ == analysis::ClosureWrites::kLanguage &&
      id < locals_.unexposed_initializations.size() && locals_.unexposed_initializations[id]) {
    const auto& prefix = *locals_.unexposed_initializations[id];
    initialized = allocation && prefix.allocation == *allocation &&
        prefix.allocation.value >= block->first_instruction &&
        prefix.allocation.value < instruction && instruction < prefix.store.value;
  }
  if (!initialized && language && writes_ == analysis::ClosureWrites::kLanguage &&
      id < module_prefix_.size() && module_prefix_[id]) {
    const auto& prefix=*module_prefix_[id];
    initialized=allocation && prefix.allocation==*allocation &&
        (prefix.capture ? *prefix.capture==creation :
         prefix.allocation.value>=block->first_instruction &&
         prefix.allocation.value<instruction && instruction<prefix.store.value);
  }
  if (!initialized && language && writes_ == analysis::ClosureWrites::kLanguage &&
      publication && publication->Initializes(locals_, creation, {id})) initialized = true;
  // Deferral: a Guarded read, or a source access under the approved premise.
  // Language obligations (handler-covered accesses) stay strict.
  const bool deferrable = requirement == analysis::CaptureDomain::kGuarded ||
      (requirement == analysis::CaptureDomain::kSourceAccess && source_tdz_);
  if (!initialized && deferrable && deferred && allocation &&
      writes_ == analysis::ClosureWrites::kLanguage) {
    // The store must be the first write executed after this allocation. Its
    // block holds the allocation and creation, so either the cell's first
    // store follows the creation in that block (instruction order is execution
    // order there, other blocks run after it), or the cell's only store lies in
    // another block. Children observe the Hole only through their own guards
    // until then; the owner's native declaration at that store reproduces it,
    // and the owner tree independently proves private scope enclosure and
    // unchanged activation count at that store.
    const auto first = std::lower_bound(locals_.stores.begin(), locals_.stores.end(), std::tuple(id, 0U),
        [](auto item, auto target) { return std::tuple(item.cell.value, item.instruction.value) < target; });
    const auto end = std::size_t(block->first_instruction) + block->instruction_count;
    if (first != locals_.stores.end() && first->cell.value == id &&
        allocation->value >= block->first_instruction && allocation->value < creation.value) {
      const bool same_block = first->instruction.value >= block->first_instruction && first->instruction.value < end;
      const auto next = std::next(first);
      const bool only = next == locals_.stores.end() || next->cell.value != id;
      if (same_block ? first->instruction.value > creation.value : only) {
        *deferred = first->instruction;
        initialized = true;
      }
    }
    if (!initialized) {
      // Guarded and approved source accesses already establish the child's
      // TDZ premise. The owner's allocation and store proof is shared.
      const auto initialization = std::lower_bound(locals_.initializations.begin(), locals_.initializations.end(), id,
          [](const auto& fact, auto cell) { return fact.cell.value < cell; });
      const auto last = std::upper_bound(first, locals_.stores.end(), id,
          [](auto cell, const auto& store) { return cell < store.cell.value; });
      // The shared initialization index folds dominated writes under their
      // first initializer. A single region must account for every write of
      // this cell. Disjoint regions do not identify one declaration.
      const bool covers = initialization != locals_.initializations.end() && initialization->cell.value == id &&
          (std::next(initialization) == locals_.initializations.end() || std::next(initialization)->cell.value != id) &&
          initialization->covered_stores == static_cast<std::size_t>(last - first);
      const auto block_of = [&](analysis::InstructionId site) -> std::optional<std::size_t> {
        const auto end = std::upper_bound(blocks.begin(), blocks.end(), site.value,
            [](auto target, const auto& item) { return target < item.first_instruction; });
        if (end == blocks.begin()) return {};
        const auto found = end - 1;
        if (site.value - found->first_instruction >= found->instruction_count) return {};
        return static_cast<std::size_t>(found - blocks.begin());
      };
      const auto a = covers ? block_of(*allocation) : std::nullopt;
      const auto dominates = [&](std::size_t target) {
        return a && *a < locals_.block_entries.size() && *a < locals_.block_exits.size() &&
            target < locals_.block_entries.size() && locals_.block_entries[*a] &&
            locals_.block_entries[*a] <= locals_.block_entries[target] &&
            locals_.block_entries[target] < locals_.block_exits[*a];
      };
      if (a && dominates(block_id) && dominates(initialization->block.value) &&
          (*a != block_id || *allocation < creation) &&
          (*a != initialization->block.value || *allocation < initialization->store)) {
        *deferred = initialization->store;
        initialized = true;
      }
    }
  }
  if (!initialized && language && allocation && writes_ == analysis::ClosureWrites::kLanguage)
    initialized = PrivateInitializationPrefix(method_, locals_, {id}, creation, *allocation).has_value();
  if (!allocation || !initialized) return Error::kInitialization;
  if (writes_ == analysis::ClosureWrites::kUnknown) {
    if (!locals_.PreservesSince(*allocation, creation)) return Error::kWrites;
  } else if (writes_ != analysis::ClosureWrites::kLanguage) return Error::kWrites;
  if (requirement == analysis::CaptureDomain::kDefined) {
    if (block_id >= defined_.block_entries.size()) return Error::kDomain;
    const auto entry = defined_.block_entries[block_id];
    auto found_guard = std::upper_bound(defined_.guards.begin(), defined_.guards.end(), std::tuple(id, entry),
        [](auto target, const auto& guard) { return target < std::tuple(guard.cell.value, guard.begin); });
    if (found_guard == defined_.guards.begin()) return Error::kDomain;
    const auto& guard = *--found_guard;
    if (guard.cell.value != id || guard.instruction.value >= method_.instructions.size() || entry < guard.begin ||
        entry >= guard.end) return Error::kDomain;
    const auto after_guard = std::upper_bound(blocks.begin(), blocks.end(), guard.instruction.value,
        [](auto target, const auto& item) { return target < item.first_instruction; });
    if (after_guard == blocks.begin()) return Error::kDomain;
    const auto guard_block = after_guard - 1;
    // A dominating guard in another block already completed on this path.
    // Instruction order is meaningful only inside its actual owning block.
    if (guard.instruction.value - guard_block->first_instruction >= guard_block->instruction_count ||
        (guard_block == block && guard.instruction >= creation)) return Error::kDomain;
  }
  return CaptureCell{cell};
}
analysis::ClosureWrites ScopeFacts::Writes() const {
  return std::visit([](const auto& input) { return input.Writes(); }, input_);
}
std::optional<abc::CodeOffset> CapturePc(const CaptureSite& site) {
  return std::visit([](const auto& creation) -> std::optional<abc::CodeOffset> {
    if constexpr (std::is_same_v<std::decay_t<decltype(creation)>, analysis::CreationBinding>) return creation.offset;
    else {
      if (creation.working_pc) return creation.working_pc;
      if (const auto* ctor = creation.owner.ConstructorSite()) return ctor->pc;
      if (const auto* member = creation.owner.ClassSite()) return member->pc;
      if (const auto* klass = creation.owner.ClassContext(); klass && klass->TemplateSite())
        return klass->TemplateSite()->installation;
      return std::nullopt;
    }
  }, site);
}
abc::MethodPosition CapturePosition(const CaptureSite& site) {
  return std::visit([](const auto& creation) {
    if constexpr (std::is_same_v<std::decay_t<decltype(creation)>, analysis::CreationBinding>) return creation.target.position;
    else return creation.owner.Position();
  }, site);
}
const analysis::ClassCreation* CaptureClassCreation(const ClassCaptureSite& site) {
  if (const auto* constructor = site.owner.ConstructorSite()) return &constructor->creation;
  if (const auto* member = site.owner.ClassSite()) return &member->creation;
  return nullptr;
}
bool ScopeFacts::Matches(analysis::InstructionId site, const CaptureSite& creation) const {
  return std::visit([&](const auto& input, const auto& occurrence) {
    return input.Matches(site, occurrence);
  }, input_, creation);
}
std::variant<CaptureCell, ScopeError> ScopeFacts::Rebase(analysis::InstructionId site,
    analysis::CapturedSlot capture, analysis::CaptureDomain domain,
    std::optional<analysis::InstructionId>* deferred, CaptureStorageForm* storage) const {
  if (storage) *storage = CaptureStorageForm::kNative;
  if (const auto* normal = std::get_if<NormalScopeFacts>(&input_))
    return normal->Rebase(site, capture, domain, deferred, &publication_);
  return std::get<ExceptionScopeFacts>(input_).Rebase(site, capture, domain, deferred, storage, &publication_);
}
}  // namespace abcd::source

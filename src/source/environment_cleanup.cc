#include "environment_cleanup.h"

#include <algorithm>
#include <bit>
#include <limits>
#include <new>
#include <stdexcept>
#include <type_traits>

#include "abcd/analysis/detail/register_identities.h"
#include "abcd/analysis/detail/register_transport.h"
#include "flow_cycles.h"

namespace abcd::source {
namespace {
using namespace analysis;
using Error = CleanupError;
void Require(bool condition, Error error) { if (!condition) throw error; }
template<class T, class... U> T Take(std::variant<U...>&& result) {
  if (auto* value = std::get_if<T>(&result)) return std::move(*value);
  return std::visit([](const auto& error) -> T {
    if constexpr (!std::is_same_v<T,std::decay_t<decltype(error)>>) throw CleanupFailure{error};
    else throw CleanupFailure{Error::kHandler};
  },result);
}
class Quota {
 public:
  explicit Quota(SemanticBudget budget) : initial_(budget), left_(budget) {}
  void Step(std::uint64_t count = 1) {
    Require(count <= left_.work,Error::kWorkLimit); left_.work -= count;
  }
  void Admit(std::size_t count, std::size_t width) {
    Require(count <= left_.bytes / width,Error::kResourceLimit); left_.bytes -= count * width;
  }
  template<class T> void Reserve(std::vector<T>& values, std::size_t count) {
    Admit(count,sizeof(T)); values.reserve(count); Admit(values.capacity()-count,sizeof(T));
  }
  template<class T> void Size(std::vector<T>& values, std::size_t count) {
    Reserve(values,count); Step(count); values.resize(count);
  }
  SemanticBudget Remaining() const { return left_; }
  std::uint64_t Work() const { return initial_.work-left_.work; }
 private:
  SemanticBudget initial_, left_;
};

const CreatePrivateNames* PrivateCreation(const SemanticOperation& operation) {
  const auto* names = std::get_if<PrivateNameOperation>(&operation);
  return names ? std::get_if<CreatePrivateNames>(names) : nullptr;
}

std::vector<PrivateNameClassObservation> FindClassModuleStores(
    const ExceptionFlow& flow, std::size_t module_stores, Quota& owner) {
  if (!module_stores) return {};
  Quota quota(owner.Remaining());
  Require(flow.frame.has_value(),Error::kOwnership);
  IdfQuota ssa_work{quota.Remaining().work};
  auto built = ExceptionSsa::Build(flow,flow.frame->registers,ssa_work,{quota.Remaining().bytes});
  auto* ssa = std::get_if<ExceptionSsa>(&built);
  if (!ssa) {
    throw std::visit([](const auto& item) {
      using T = std::decay_t<decltype(item)>;
      if constexpr (requires { T::kResourceLimit; T::kWorkLimit; }) {
        if (item == T::kResourceLimit) return Error::kResourceLimit;
        if (item == T::kWorkLimit) return Error::kWorkLimit;
      } else if constexpr (std::is_same_v<T,RegisterUseFailure>) {
        if (item.kind == RegisterUseError::kResourceLimit) return Error::kResourceLimit;
        if (item.kind == RegisterUseError::kWorkLimit) return Error::kWorkLimit;
      }
      return Error::kOwnership;
    },built);
  }
  quota.Admit(ssa->AllocatedBytes(),1); quota.Step(ssa_work.Consumed());
  const auto reads = ssa->AllReads();
  const auto roots = analysis::detail::IndexRegisterIdentities(*ssa,quota,[&](const auto& add) {
    const auto lookup_work = std::bit_width(ssa->Values().size()) + 1;
    for (const auto& read : reads) {
      quota.Step();
      const auto& node = flow.nodes[read.instruction.value];
      const auto& op = flow.instructions[node.instruction.value].operation;
      if (read.ordinal || node.phase != ExceptionPhase::kBefore || !analysis::detail::RegisterTransport(op)) continue;
      for (const auto& arc : std::span(node.successors).first(node.successor_count)) {
        quota.Step();
        if (arc.kind != ExceptionArcKind::kNormal) continue;
        const auto& commit = flow.nodes[arc.target.value];
        Require(commit.phase == ExceptionPhase::kCommit && commit.instruction == node.instruction,Error::kOwnership);
        quota.Step(lookup_work);
        const auto write = ssa->Write(arc.target);
        Require(write.has_value(),Error::kOwnership);
        add(read.value,*write);
      }
    }
  });
  std::vector<PrivateNameClassObservation> result;
  quota.Reserve(result,module_stores);
  for (const auto& read : reads) {
    quota.Step();
    const auto& observer = flow.nodes[read.instruction.value];
    if (read.ordinal || observer.phase != ExceptionPhase::kBefore ||
        !std::holds_alternative<ModuleStore>(flow.instructions[observer.instruction.value].operation)) continue;
    const auto root = roots.roots[read.value.value];
    if (!root) continue;
    const auto* defined = std::get_if<InstructionValue>(&ssa->Values()[root->value].origin);
    if (!defined) continue;
    const auto& node = flow.nodes[defined->instruction.value];
    if (node.phase == ExceptionPhase::kCommit &&
        std::holds_alternative<ClassCreation>(flow.instructions[node.instruction.value].operation))
      result.push_back({{defined->instruction.value},{read.instruction.value}});
  }
  if (!result.empty()) {
    // One static class definition can produce different objects on different
    // loop visits. Acyclic class commits prove unique execution even if the
    // rest of the method contains loops or other class creations.
    auto analyzed = AnalyzeFlowCycles(flow,quota.Remaining());
    const auto* cycles = std::get_if<FlowCycles>(&analyzed);
    if (!cycles)
      throw std::get<TreeStructureError>(analyzed) == TreeStructureError::kWorkLimit ?
          Error::kWorkLimit : Error::kResourceLimit;
    quota.Step(cycles->work);
    quota.Step(result.size());
    std::erase_if(result,[&](const auto& site) { return cycles->cyclic[site.class_commit.value]; });
  }
  owner.Step(quota.Work());
  owner.Admit(result.capacity(),sizeof(PrivateNameClassObservation));
  return result;
}

std::vector<PrivateNamePreparation> PreparePrivateNames(const ExceptionFlow& flow,
    const EnvironmentFrames& frames, std::span<const std::optional<ExceptionNodeId>> before,
    std::size_t creation_count, std::size_t module_stores, Quota& quota) {
  struct Site { ExceptionNodeId before; const PushEnvironment* frame; };
  std::vector<Site> sites;
  quota.Reserve(sites,creation_count);
  std::size_t slot_count = 0;
  for (const auto& observation : frames.Observations()) {
    quota.Step();
    const auto* observer = std::get_if<EnvironmentFrameObserver>(&observation.operation);
    if (!observer || *observer != EnvironmentFrameObserver::kCreatePrivateNames) continue;
    const auto allocation = frames.AllocationBefore(observation.phase);
    if (!allocation) continue;
    const auto& push = flow.nodes[allocation->value];
    const auto* frame = std::get_if<PushEnvironment>(&flow.instructions[push.instruction.value].operation);
    Require(push.phase == ExceptionPhase::kCommit && frame,Error::kOwnership);
    if (!frame->slots) continue;
    Require(frame->slots <= std::numeric_limits<std::size_t>::max() - slot_count,Error::kResourceLimit);
    slot_count += frame->slots;
    Require(sites.size() < creation_count,Error::kOwnership);
    sites.push_back({observation.phase,frame});
  }
  if (sites.empty()) return {};
  std::vector<EnvironmentSlotCheck> checks;
  quota.Reserve(checks,slot_count);
  quota.Step(slot_count);
  for (const auto& site : sites)
    for (std::uint16_t slot = 0; slot < site.frame->slots; ++slot)
      checks.push_back({site.before,CapturedDepth{0},LexicalSlot{slot}});
  const auto class_observers = FindClassModuleStores(flow,module_stores,quota);
  auto writes = Take<EnvironmentSlotWrites>(
      AnalyzeEnvironmentSlotWrites(flow,frames,{},quota.Remaining(),{},checks,{},class_observers));
  quota.Admit(writes.AllocatedBytes(),1); quota.Step(writes.work);
  std::vector<std::pair<ExceptionNodeId,abc::CodeOffset>> publications;
  quota.Reserve(publications,writes.observed_installations.size());
  for (const auto& event : writes.observed_installations) {
    quota.Step();
    const auto phase = before[flow.nodes[event.commit.value].instruction.value];
    if (!phase) continue;
    const auto origin = std::lower_bound(writes.private_classes.begin(),writes.private_classes.end(),*phase,
        [&](const auto& site, ExceptionNodeId id) { quota.Step(); return site.installation < id; });
    if (origin == writes.private_classes.end() || origin->installation != *phase ||
        origin->frame != event.frame || origin->class_commit != event.observation.class_commit) continue;
    publications.emplace_back(*phase,flow.instructions[flow.nodes[event.observation.observer.value].instruction.value].pc);
  }
  std::sort(publications.begin(),publications.end(),[&](const auto& a, const auto& b) {
    quota.Step(); return a < b;
  });
  std::vector<PrivateNamePreparation> result;
  quota.Reserve(result,sites.size());
  // The frame observations and the slot solver's results are in phase order.
  // Join them once for all installations, including multiple classes in a method.
  auto site = sites.begin();
  auto use = writes.uses.begin();
  auto publication = publications.begin();
  for (const auto& candidate : writes.private_classes) {
    quota.Step();
    while (site != sites.end() && site->before < candidate.installation) {
      quota.Step(); ++site;
    }
    Require(site != sites.end() && site->before == candidate.installation,Error::kOwnership);
    const auto& installation = flow.instructions[flow.nodes[site->before.value].instruction.value];
    const auto* creation = PrivateCreation(installation.operation);
    Require(creation != nullptr,Error::kOwnership);
    const auto& class_site = flow.instructions[flow.nodes[candidate.class_commit.value].instruction.value];
    auto& prepared = result.emplace_back(PrivateNamePreparation{
        installation.pc,*creation,*site->frame,{},class_site.pc,{}});
    const auto first_publication = publication;
    while (publication != publications.end() && publication->first == candidate.installation) {
      quota.Step(); ++publication;
    }
    quota.Reserve(prepared.module_stores,publication-first_publication);
    for (auto item = first_publication; item != publication; ++item) {
      quota.Step();
      prepared.module_stores.push_back(item->second);
    }
    quota.Reserve(prepared.direct_domains,site->frame->slots);
    quota.Step(site->frame->slots);
    // These domains describe direct effects only. Calling a closure that
    // can write the frame would invalidate the installation premise.
    prepared.direct_domains.resize(site->frame->slots,ValueKinds::Unknown());
    while (use != writes.uses.end() && use->phase <= candidate.installation) {
      quota.Step();
      if (use->phase == candidate.installation && use->frame == candidate.frame &&
          use->use == EnvironmentSlotUse::kCheck &&
          use->writer == EnvironmentSlotWriter::kAllocation)
        prepared.direct_domains[use->slot.value] = ValueKinds::Hole();
      ++use;
    }
  }
  std::sort(result.begin(),result.end(),[&](const auto& a, const auto& b) {
    quota.Step(); return a.installation.value < b.installation.value;
  });
  return result;
}
}  // namespace

std::variant<EnvironmentCleanup, CleanupFailure> EnvironmentCleanup::Build(
    const abc::MethodBody& body, abc::ProfileId profile, const abc::FrameLayout& frame,
    SemanticBudget budget) {
  try {
    Quota quota(budget); quota.Step(); quota.Admit(1,sizeof(EnvironmentCleanup));
    Require(!body.tries.empty() && !body.handlers.empty(),Error::kNoRegions);
    constexpr auto kMaxId = std::numeric_limits<std::uint32_t>::max();
    Require(body.instructions.size() <= kMaxId && body.handlers.size() <= kMaxId,Error::kResourceLimit);
    // Cleanup proves the handler, not the protected operation's source
    // spelling. An unbound private name keeps its real throw edge here.
    EnvironmentCleanup result{profile,frame};
    auto flow = Take<ExceptionFlow>(BuildExceptionFlow(body,profile,frame.registers,
        {quota.Remaining().bytes,quota.Remaining().work},{},&frame,{},{},
        PrivateNameUse::kObserve,&result.dispatch_));
    quota.Admit(flow.allocated_bytes,1); quota.Step(flow.work_units);
    quota.Admit(result.dispatch_.spans.capacity(),sizeof(DispatchSpan));
    std::vector<std::optional<ExceptionNodeId>> before;
    std::vector<std::optional<HandlerId>> owners;
    std::vector<std::optional<InstructionId>> allocations;
    std::vector<std::uint8_t> referenced;
    quota.Size(before,flow.instructions.size()); quota.Size(owners,flow.instructions.size());
    quota.Size(referenced,body.handlers.size());
    std::size_t private_creations = 0, module_stores = 0;
    for (std::size_t i = 0; i < flow.nodes.size(); ++i) {
      quota.Step(); const auto& node = flow.nodes[i];
      if (node.phase != ExceptionPhase::kBefore) continue;
      Require(node.instruction.value < before.size() && !before[node.instruction.value],Error::kHandler);
      before[node.instruction.value] = ExceptionNodeId{static_cast<std::uint32_t>(i)};
      const auto& op = flow.instructions[node.instruction.value].operation;
      private_creations += PrivateCreation(op) != nullptr;
      module_stores += std::holds_alternative<ModuleStore>(op);
    }
    std::optional<EnvironmentFrames> frames;
    std::optional<EnvironmentFlow> environments;
    if (private_creations) {
      // Private installations and cleanup pops both consume physical frame
      // identity. Keep the same frame SSA and original exception edges.
      frames.emplace(Take<EnvironmentFrames>(EnvironmentFrames::Build(flow,quota.Remaining())));
      quota.Admit(frames->AllocatedBytes(),1); quota.Step(frames->Work());
    } else {
      environments.emplace(Take<EnvironmentFlow>(AnalyzeExceptionEnvironments(
          flow, {quota.Remaining().bytes}, ExceptionEnvironmentUse::kExact)));
      quota.Admit(environments->allocated_bytes,1); quota.Step(environments->instruction_visits);
      quota.Size(allocations,environments->environments.Size());
      for (const auto& allocation : environments->allocations) {
        quota.Step();
        Require(allocation.environment.value < allocations.size() && allocation.instruction < flow.nodes.size(),Error::kOwnership);
        const auto& node = flow.nodes[allocation.instruction];
        Require(node.phase == ExceptionPhase::kCommit &&
            std::holds_alternative<PushEnvironment>(flow.instructions[node.instruction.value].operation),Error::kOwnership);
        allocations[allocation.environment.value] = node.instruction;
      }
    }
    const auto allocation_for_pop = [&](ExceptionNodeId phase) -> InstructionId {
      if (frames) {
        const auto allocation = frames->AllocationBefore(phase);
        Require(allocation.has_value(),Error::kOwnership);
        const auto& node = flow.nodes[allocation->value];
        Require(node.phase == ExceptionPhase::kCommit &&
            std::holds_alternative<PushEnvironment>(flow.instructions[node.instruction.value].operation),Error::kOwnership);
        return node.instruction;
      }
      const auto& state = environments->before[phase.value];
      const auto* local = state ? std::get_if<EnvironmentId>(&*state) : nullptr;
      Require(local && local->value < allocations.size() && allocations[local->value],Error::kOwnership);
      return *allocations[local->value];
    };
    for (const auto& region : body.tries) {
      quota.Step();
      Require(region.handler_count == 1 && region.first_handler < referenced.size(),Error::kHandler);
      referenced[region.first_handler] = 1;
    }
    const auto boundary = [&](std::uint64_t pc) {
      return std::lower_bound(flow.instructions.begin(),flow.instructions.end(),pc,
          [&](const auto& instruction, auto value) { quota.Step(); return instruction.pc.value < value; });
    };
    quota.Reserve(result.handlers_,body.handlers.size()); quota.Reserve(result.pops_,body.instructions.size());
    quota.Reserve(result.moves_,body.instructions.size());
    for (std::size_t h = 0; h < body.handlers.size(); ++h) {
      quota.Step(); const auto& handler = body.handlers[h];
      Require(referenced[h] && !handler.type,Error::kHandler);
      const auto start = boundary(handler.offset.value);
      Require(start != flow.instructions.end() && start->pc == handler.offset,Error::kHandler);
      const auto first = static_cast<std::size_t>(start-flow.instructions.begin());
      std::size_t last;
      if (handler.length != 0) {
        const auto end = boundary(std::uint64_t(handler.offset.value) + handler.length);
        Require(start != end,Error::kHandler);
        last = static_cast<std::size_t>(end-flow.instructions.begin())-1;
      } else {
        // es2abc may record code_size 0; the pinned interpreter uses only the
        // start. The handler then extends linearly to its first THROW.
        last = first;
        while (last < flow.instructions.size() &&
               !std::holds_alternative<ThrowOperation>(flow.instructions[last].operation)) { quota.Step(); ++last; }
        Require(last < flow.instructions.size(),Error::kHandler);
      }
      std::vector<std::uint64_t> stored;
      quota.Reserve(stored, last - first + 1);
      const auto first_pop = static_cast<std::uint32_t>(result.pops_.size());
      for (auto i = first; i <= last; ++i) {
        quota.Step(); const auto& instruction = flow.instructions[i];
        Require(!owners[i] && before[i],Error::kHandler); owners[i] = HandlerId{static_cast<std::uint32_t>(h)};
        const auto& node = flow.nodes[before[i]->value];
        if (i == last) {
          const auto* rethrow = std::get_if<ThrowOperation>(&instruction.operation);
          Require(rethrow && rethrow->kind==ThrowKind::kValue && std::holds_alternative<Accumulator>(rethrow->value) && node.exception &&
              !node.exception->target && instruction.effects.exceptional == ExceptionalCompletion::kAlwaysThrow,
              Error::kRethrow);
          continue;
        }
        if (const auto* move = std::get_if<ScalarAssignment>(&instruction.operation)) {
          // `sta vR` saves the pending exception; `lda vR` restores it from a
          // register saved here. Neither throws nor has effects; THROW leaves
          // the method below, so the registers are dead afterwards.
          const auto* from = std::get_if<ScalarValue>(&move->expression);
          Require(from && move->completion == CompletionEffect::kNormal &&
              instruction.effects.exceptional == ExceptionalCompletion::kImpossible &&
              instruction.effects.normal == LanguageEffect::kNone &&
              instruction.effects.before_throw == LanguageEffect::kNone,Error::kHandler);
          if (const auto* reg = std::get_if<abc::RegisterId>(&move->destination)) {
            Require(std::holds_alternative<Accumulator>(*from),Error::kHandler);
            stored.push_back(reg->value);
          } else {
            const auto* source = std::get_if<abc::RegisterId>(&*from);
            Require(source && std::find(stored.begin(),stored.end(),source->value) != stored.end(),Error::kHandler);
          }
          result.moves_.push_back(InstructionId{static_cast<std::uint32_t>(i)});
          continue;
        }
        Require(std::holds_alternative<PopEnvironment>(instruction.operation) &&
            !instruction.effects.normal_registers.write &&
            instruction.effects.exceptional == ExceptionalCompletion::kImpossible &&
            instruction.effects.before_throw == LanguageEffect::kNone &&
            instruction.effects.normal == (LanguageEffect::kEnvironmentRead | LanguageEffect::kEnvironmentWrite),Error::kHandler);
        result.pops_.push_back({InstructionId{static_cast<std::uint32_t>(i)},allocation_for_pop(*before[i])});
      }
      Require(result.pops_.size() > first_pop,Error::kHandler);
      result.handlers_.push_back({HandlerId{static_cast<std::uint32_t>(h)},
          InstructionId{static_cast<std::uint32_t>(last)},first_pop,
          static_cast<std::uint32_t>(result.pops_.size()-first_pop)});
    }
    // Catch installs the pending exception in acc. Only linear POPLEXENV nodes
    // may precede THROW acc; a normal jump into the same bytes bypasses Catch
    // and must not be mistaken for a transparent exceptional path.
    for (const auto& node : flow.nodes) {
      quota.Step();
      for (std::uint8_t i = 0; i < node.successor_count; ++i) {
        quota.Step(); const auto& arc = node.successors[i]; const auto& target = flow.nodes[arc.target.value];
        const auto owner = owners[target.instruction.value];
        if (!owner || target.phase == ExceptionPhase::kCatch) continue;
        Require(owners[node.instruction.value] == owner && arc.kind != ExceptionArcKind::kException,Error::kEntry);
      }
    }
    result.bytes_ = sizeof(EnvironmentCleanup) + result.handlers_.capacity()*sizeof(CleanupHandler) + result.pops_.capacity()*sizeof(CleanupPop) +
        result.moves_.capacity()*sizeof(InstructionId) + result.dispatch_.spans.capacity()*sizeof(DispatchSpan);
    if (frames) {
      result.private_names_ = PreparePrivateNames(flow,*frames,before,private_creations,module_stores,quota);
      result.bytes_ += result.private_names_.capacity()*sizeof(PrivateNamePreparation);
      for (const auto& site : result.private_names_) {
        quota.Step(); result.bytes_ += site.direct_domains.capacity()*sizeof(ValueKinds);
        result.bytes_ += site.module_stores.capacity()*sizeof(abc::CodeOffset);
      }
    }
    result.work_ = quota.Work(); return result;
  } catch (const CleanupFailure& failure) { return failure;
  } catch (Error error) { return CleanupFailure{error};
  } catch (const std::bad_alloc&) { return CleanupFailure{Error::kResourceLimit};
  } catch (const std::length_error&) { return CleanupFailure{Error::kResourceLimit}; }
}
const PrivateNamePreparation* EnvironmentCleanup::PrivateNamesAt(abc::CodeOffset pc) const {
  const auto site = std::lower_bound(private_names_.begin(),private_names_.end(),pc,
      [](const auto& item, abc::CodeOffset value) { return item.installation.value < value.value; });
  return site != private_names_.end() && site->installation == pc ? &*site : nullptr;
}
bool OnlyEnvironmentCleanupHandlers(const abc::MethodBody& body) {
  for (const auto& handler : body.handlers) {
    if (handler.type) return false;
    const auto start = std::lower_bound(body.instructions.begin(), body.instructions.end(), handler.offset,
        [](const auto& instruction, auto offset) { return instruction.offset.value < offset.value; });
    if (start == body.instructions.end() || start->offset != handler.offset) return false;
    const std::uint64_t end = handler.length ? std::uint64_t(handler.offset.value) + handler.length
                                             : std::numeric_limits<std::uint64_t>::max();
    bool popped = false, thrown = false;
    for (auto it = start; it != body.instructions.end() && it->offset.value < end; ++it) {
      const auto opcode = it->decoded.opcode;
      if (opcode == abc::Opcode::kTHROW_PREF_NONE) { thrown = true; break; }
      if (opcode == abc::Opcode::kPOPLEXENV || opcode == abc::Opcode::kDEPRECATED_POPLEXENV_PREF_NONE) {
        popped = true; continue;
      }
      if (opcode != abc::Opcode::kSTA_V8 && opcode != abc::Opcode::kLDA_V8) return false;
    }
    if (!popped || !thrown) return false;
  }
  return true;
}
}  // namespace abcd::source

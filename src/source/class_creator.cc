// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "class_creator.h"
#include "class_initializers.h"

#include <algorithm>
#include <new>
#include <stdexcept>

#include "function_file.h"
#include "phased_function_file.h"
namespace abcd::source {
const FileFunction* ClassCreator::Normal() const {
  const auto p = std::get_if<const FileFunction*>(&input_);
  return p ? *p : nullptr;
}
const FilePhasedFunction* ClassCreator::Phase() const {
  const auto p = std::get_if<const FilePhasedFunction*>(&input_);
  return p ? *p : nullptr;
}
ClassCreator ClassCreator::AsModuleEntry() const {
  ClassCreator result = *this;
  result.module_entry_ = true;
  return result;
}
const analysis::ValueProgram& ClassCreator::Graph() const {
  return Phase() ? Phase()->Phases().Graph() : Normal()->values.graph;
}
const RouteInputIdentity& ClassCreator::Identity() const {
  return Phase() ? Phase()->Phases().Identity() : Normal()->input.Identity();
}
abc::EntityOffset ClassCreator::Method() const {
  return Phase() ? Phase()->Phases().Target() : Normal()->input.Method();
}
abc::EntityOffset ClassCreator::Record() const {
  return Phase() ? Phase()->Record() : Normal()->input.Record();
}
const abc::MethodBody& ClassCreator::Body() const {
  return Phase() ? Phase()->Body() : Normal()->body;
}
std::span<const analysis::SemanticInstruction> ClassCreator::Instructions()
    const {
  return Phase()
             ? std::span<const analysis::SemanticInstruction>(
                   Phase()->Phases().TreeInput(Body()).input.flow.instructions)
             : std::span<const analysis::SemanticInstruction>(
                   Normal()->input.Input().instructions);
}
std::span<const analysis::ValueClassHeritage> ClassCreator::Classes() const {
  return Phase() ? std::span<const analysis::ValueClassHeritage>(
                       Phase()->Phases().Classes().heritage.classes)
                 : std::span<const analysis::ValueClassHeritage>(
                       Normal()->values.classes.classes);
}
// Phased installations are admitted only when they throw to the caller or a
// forwarding cleanup handler (FindClassDefinitions).
std::span<const ClassDefinitionSite> ClassCreator::Definitions() const {
  return Phase() ? std::span<const ClassDefinitionSite>{Phase()->Phases().Classes().definitions}
                 : Normal()->values.definitions.sites;
}
std::span<const ClassInitializerCall> ClassCreator::Initializers() const {
  return Phase() ? std::span<const ClassInitializerCall>{Phase()->Phases().Classes().initializers}
                 : Normal()->values.initializers.calls;
}
const ClassInitializerCalls* ClassCreator::InitializerFacts() const {
  const auto* normal = Normal();
  return normal && normal->values.initializers.Matches(normal->values.graph)
      ? &normal->values.initializers : nullptr;
}
std::span<const ClassInstanceInitializer> ClassCreator::Instances() const {
  return Phase() ? std::span<const ClassInstanceInitializer>{}
                 : Normal()->values.initializers.instances;
}
std::span<const analysis::InstructionId> ClassCreator::Children() const {
  return Phase() ? Phase()->Children() : Normal()->input.Children();
}
const ClassSelfOrder* ClassCreator::SelfOrder() const {
  if (Phase()) return Phase()->SelfOrder();
  return Normal() && Normal()->self_order ? &*Normal()->self_order : nullptr;
}
ClassSelfDeferred* ClassCreator::Self(analysis::OpId creation) const {
  const auto entries = Phase() ? Phase()->ClassSelf() :
      Normal() ? std::span{Normal()->class_self} : std::span<const std::shared_ptr<ClassSelfDeferred>>{};
  return creation.value < entries.size() ? entries[creation.value].get() : nullptr;
}
const analysis::ValueEnvironments* ClassCreator::Environments() const {
  return Phase()                         ? Phase()->Phases().CellEnvironments()
         : Normal()->values.environments ? &*Normal()->values.environments
                                         : nullptr;
}
std::optional<analysis::CaptureChain> ClassCreator::CaptureChainAt(analysis::OpId creation) const {
  const auto* environments = Environments();
  if (!environments || environments->flow.renewal ||
      (environments->flow.demand && !environments->flow.demand->alternative_arrivals.empty()) ||
      environments->revision != Graph().revision || environments->cfg_revision != Graph().cfg_revision)
    return {};
  const auto& flow = environments->flow;
  if (creation.value >= flow.before.size() || !flow.before[creation.value]) return {};
  return flow.environments.Chain(*flow.before[creation.value]);
}
analysis::EntryFrameCount ClassCreator::EntryFramesAt(analysis::OpId creation) const {
  using namespace analysis;
  const auto& graph = Graph();
  if (creation.value >= graph.ops.size()) return {};
  const auto chain = CaptureChainAt(creation);
  if (!chain) return {};
  const auto* klass = std::get_if<ValueClassCreation>(&graph.ops[creation.value].operation);
  const bool module_entry = module_entry_ || (Phase() && Phase()->IsModuleEntry());
  // The pinned loader supplies GlobalEnv to the module function. An ordinary
  // class captures the verified local chain without another lexical parent.
  const auto coverage = module_entry && klass && klass->kind == abc::ClassKind::kOrdinary &&
          !chain->outer.value ? EntryFrameCoverage::kModuleChain : EntryFrameCoverage::kKnownPrefix;
  return {chain->locals, coverage};
}
analysis::EntryFrameCount ClassCreator::EntryFramesAt(
    analysis::OpId creation, const analysis::OrdinaryCapture&) const {
  using namespace analysis;
  if (creation.value >= Graph().ops.size() ||
      !std::holds_alternative<ValueFunctionCreation>(Graph().ops[creation.value].operation)) return {};
  const auto chain = CaptureChainAt(creation);
  if (!chain) return {};
  const bool module_entry = module_entry_ || (Phase() && Phase()->IsModuleEntry());
  return {chain->locals, module_entry && !chain->outer.value
      ? EntryFrameCoverage::kModuleChain : EntryFrameCoverage::kKnownPrefix};
}
const analysis::ValueEnvironments* ClassCreator::SendableEnvironments() const {
  return Phase() ? Phase()->Phases().SendableEnvironments().get() : nullptr;
}
analysis::ModuleDomain ClassCreator::ModuleDomain() const {
  if (const auto* phased = Phase()) return phased->ModuleDomain();
  if (const auto* normal = Normal()) return normal->input.ModuleDomain();
  return analysis::ModuleDomain::kOrdinary;
}
const CellPlan* ClassCreator::Cells() const {
  return Phase()                  ? Phase()->Phases().Cells()
         : Normal()->values.cells ? &*Normal()->values.cells
                                  : nullptr;
}
std::optional<analysis::InstructionId> ClassCreator::FindSite(
    abc::CodeOffset pc) const {
  if (Phase()) {
    const auto& sources = Phase()->Phases().Classes().sources;
    const auto it =
        std::lower_bound(sources.begin(), sources.end(), pc,
                         [](const auto& a, auto b) { return a.pc < b; });
    if (it != sources.end() && it->pc == pc) return it->instruction;
    // Other creations (member methods): original coordinates keep the
    // instruction order, so search them by original PC and require equality.
    const auto instructions = Instructions();
    const auto original = [](const auto& instruction) { return instruction.origin.value_or(instruction.pc); };
    const auto found = std::lower_bound(instructions.begin(), instructions.end(), pc,
        [&](const auto& a, auto b) { return original(a) < b; });
    if (found == instructions.end() || original(*found) != pc) return {};
    return analysis::InstructionId{static_cast<std::uint32_t>(found - instructions.begin())};
  }
  const auto instructions = Instructions();
  const auto it =
      std::lower_bound(instructions.begin(), instructions.end(), pc,
                       [](const auto& a, auto b) { return a.pc < b; });
  if (it == instructions.end() || it->pc != pc) return {};
  return analysis::InstructionId{
      static_cast<std::uint32_t>(it - instructions.begin())};
}
std::optional<analysis::InstructionId> ClassCreator::Site(
    const FunctionContext& owner) const {
  if (const auto* c = owner.ConstructorSite())
    return FindSite(c->original_pc.value_or(c->pc));
  if (const auto* c = owner.ClassSite()) return FindSite(c->pc);
  if (const auto* c = owner.CreationSite()) return FindSite(c->pc);
  return {};
}
std::optional<PhasedClassPoint> ClassCreator::Point(analysis::OpId id) const {
  if (!Phase()) return {};
  const auto& graph = Graph();
  if (id.value >= graph.ops.size()) return {};
  const auto& op = graph.ops[id.value];
  if (op.life != analysis::ValueLife::kLive ||
      !std::holds_alternative<analysis::ValueClassCreation>(op.operation) ||
      !op.result || op.result->value >= graph.values.size() ||
      op.origin.value >= graph.origins.size() ||
      op.block.value >= graph.phases.size())
    return {};
  const auto& origin = graph.origins[op.origin.value];
  const auto& phase = graph.phases[op.block.value];
  if (origin.site.value >= graph.input.sites.size() ||
      graph.input.sites[origin.site.value] != id ||
      phase.phase != analysis::ExceptionPhase::kBefore ||
      phase.operation != id || phase.instruction != origin.site)
    return {};
  const auto* result =
      std::get_if<analysis::OpResult>(&graph.values[op.result->value].origin);
  if (!result || result->op != id || !result->commit ||
      result->commit->value >= graph.phases.size())
    return {};
  const auto& commit = graph.phases[result->commit->value];
  if (commit.phase != analysis::ExceptionPhase::kCommit ||
      commit.operation != id || commit.instruction != origin.site)
    return {};
  const auto input = Phase()->Phases().TreeInput(Body()).input;
  if (phase.input.value >= input.environments.before.size() ||
      !input.environments.before[phase.input.value] ||
      phase.input.value >= input.flow.nodes.size() ||
      commit.input.value >= input.flow.nodes.size())
    return {};
  const auto& node = input.flow.nodes[phase.input.value];
  const auto& committed = input.flow.nodes[commit.input.value];
  if (node.phase != analysis::ExceptionPhase::kBefore ||
      node.instruction.value != origin.site.value ||
      committed.phase != analysis::ExceptionPhase::kCommit ||
      committed.instruction != node.instruction)
    return {};
  std::optional<analysis::EnvironmentRef> sendable_environment;
  if (std::get<analysis::ValueClassCreation>(op.operation).kind == abc::ClassKind::kSendable) {
    const auto* module = SendableEnvironments();
    if (!module || module->space != analysis::ValueEnvironmentSpace::kSendableModule ||
        module->revision != graph.revision || module->cfg_revision != graph.cfg_revision ||
        id.value >= module->flow.before.size() || !module->flow.before[id.value])
      return {};
    sendable_environment = module->flow.before[id.value];
  }
  return PhasedClassPoint{
      id,
      {origin.site.value},
      origin.pc,
      origin.original.value_or(origin.pc),
      phase.input,
      commit.input,
      *input.environments.before[phase.input.value],
      node.exception ? node.exception->target : std::nullopt,
      sendable_environment};
}
bool PhasedClassBinding::Matches(ClassCreator c, analysis::OpId op) const {
  return c.Phase() && c.Identity() == identity_ && c.Method() == method_ &&
         c.Graph().revision == revision_ && c.Graph().cfg_revision == cfg_ &&
         op == point_.operation && c.Point(op) == point_;
}
std::variant<PhasedClassSites, analysis::ValueHeritageError>
BuildPhasedClassSites(const analysis::ValueProgram& graph,
                      analysis::SemanticBudget budget) {
  using Error = analysis::ValueHeritageError;
  const auto initial = budget;
  try {
    auto found = analysis::AnalyzeValueHeritage(graph, budget);
    if (const auto* e = std::get_if<Error>(&found)) return *e;
    PhasedClassSites sites;
    sites.heritage = std::get<analysis::ValueHeritages>(std::move(found));
    if (sites.heritage.allocated_bytes > budget.bytes)
      return Error::kResourceLimit;
    if (sites.heritage.work > budget.work) return Error::kWorkLimit;
    budget.bytes -= sites.heritage.allocated_bytes;
    budget.work -= sites.heritage.work;
    const auto n = sites.heritage.classes.size();
    if (n > budget.bytes / sizeof(PhasedClassSites::Source))
      return Error::kResourceLimit;
    budget.bytes -= n * sizeof(PhasedClassSites::Source);
    sites.sources.reserve(n);
    if (sites.sources.capacity() - n >
        budget.bytes / sizeof(PhasedClassSites::Source))
      return Error::kResourceLimit;
    budget.bytes -=
        (sites.sources.capacity() - n) * sizeof(PhasedClassSites::Source);
    const auto step = [&] {
      if (!budget.work) throw Error::kWorkLimit;
      --budget.work;
    };
    for (const auto& site : sites.heritage.classes) {
      step();
      const auto& op = graph.ops[site.operation.value];
      if (op.origin.value >= graph.origins.size()) return Error::kInput;
      const auto& origin = graph.origins[op.origin.value];
      if (origin.site.value >= graph.input.sites.size() ||
          graph.input.sites[origin.site.value] != site.operation)
        return Error::kInput;
      sites.sources.push_back(
          {origin.original.value_or(origin.pc), {origin.site.value}});
    }
    std::sort(sites.sources.begin(), sites.sources.end(),
              [&](const auto& a, const auto& b) {
                step();
                return a.pc < b.pc;
              });
    for (std::size_t i = 1; i < n; ++i) {
      step();
      if (sites.sources[i - 1].pc == sites.sources[i].pc) return Error::kInput;
    }
    auto calls = FindClassInitializerCalls(graph, budget);
    if (const auto* error = std::get_if<ClassInitializerError>(&calls))
      return *error == ClassInitializerError::kResourceLimit ? Error::kResourceLimit :
          *error == ClassInitializerError::kWorkLimit ? Error::kWorkLimit : Error::kInput;
    auto& initializers = std::get<ClassInitializerCalls>(calls);
    if (initializers.allocated_bytes > budget.bytes) return Error::kResourceLimit;
    if (initializers.work > budget.work) return Error::kWorkLimit;
    budget.bytes -= initializers.allocated_bytes; budget.work -= initializers.work;
    sites.initializers = std::move(initializers.calls);
    auto definitions = FindClassDefinitions(graph, budget);
    if (const auto* error = std::get_if<ClassDefinitionError>(&definitions))
      return *error == ClassDefinitionError::kResourceLimit ? Error::kResourceLimit :
          *error == ClassDefinitionError::kWorkLimit ? Error::kWorkLimit : Error::kInput;
    auto& members = std::get<ClassDefinitionSites>(definitions);
    if (members.allocated_bytes > budget.bytes) return Error::kResourceLimit;
    if (members.work > budget.work) return Error::kWorkLimit;
    budget.bytes -= members.allocated_bytes; budget.work -= members.work;
    sites.definitions = std::move(members.sites);
    sites.allocated_bytes = initial.bytes - budget.bytes;
    sites.work = initial.work - budget.work;
    return sites;
  } catch (Error error) {
    return error;
  } catch (const std::bad_alloc&) {
    return Error::kResourceLimit;
  } catch (const std::length_error&) {
    return Error::kResourceLimit;
  }
}
}  // namespace abcd::source

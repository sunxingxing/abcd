// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <array>
#include <bit>
#include <limits>
#include <map>
#include <ranges>
#include <unordered_map>
#include <utility>

#include "abcd/artifact/call_binding.h"
#include "abcd/artifact/dispatch_table.h"
#include "abcd/graph/dense_components.h"
#include "abcd/graph/dominance_index.h"
#include "abcd/graph/strong_components.h"
#include "abcd/graph/value_flow.h"
#include "abcd/ir/call_contract.h"
#include "abcd/ir/exception_routes.h"
#include "abcd/native/call_view.h"
#include "abcd/native/recover.h"
#include "abcd/native/register_access.h"
#include "../phase_arena.h"
#include "cleanup_regions.h"
#include "condition_values.h"
#include "discovery.h"
#include "integer_call.h"
#include "landing_reading.h"
#include "scalar_transfer.h"

namespace abcd::artifact {
bool ProfileDependencies::Close(std::size_t id) {
  using Step = graph::ComponentStep<std::size_t>;
  struct Frame {
    Node* node;
    std::size_t parent, low, cursor = 0;
  };
  std::vector<Frame> stack;
  auto enter = [&](std::size_t target, std::size_t parent) -> Step {
    if (target >= backend_.Functions().size()) return {Step::kReject};
    auto [it, fresh] = nodes_.try_emplace(target);
    auto& node = it->second;
    if (!fresh) {
      if (node.state == Node::kClosed) return {Step::kEnd};
      if (node.state == Node::kRejected) return {Step::kReject};
      return {Step::kActive, node.slot};
    }
    std::optional<RecoveryEvidence> facts;
    if (refused_) facts.emplace();
    auto definition = backend_.RecoverProfileDefinition(profile_, target, binding_, facts ? &*facts : nullptr);
    if (!definition || definition->text.empty()) {
      node.state = Node::kRejected;
      if (facts && facts->verification.refusal) refused_(target, *facts);
      return {Step::kReject};
    }
    node.definition = std::move(*definition);
    node.slot = stack.size();
    stack.push_back({&node, parent, node.slot});
    return {Step::kChild, node.slot};
  };
  const auto root = enter(id, 0);
  if (root.kind != Step::kChild) return root.kind == Step::kEnd;
  auto next = [&](std::size_t current) -> Step {
    const auto& targets = stack[current].node->definition.targets;
    while (stack[current].cursor < targets.size()) {
      const auto target = targets[stack[current].cursor++];
      auto step = enter(target, current);
      if (step.kind != Step::kEnd) return step;
    }
    return {Step::kEnd};
  };
  auto finish = [&](std::size_t current, bool closes, std::size_t& parent) {
    parent = stack[current].parent;
    if (closes) {
      while (stack.size() > current) {
        stack.back().node->state = Node::kClosed;
        stack.pop_back();
      }
    }
    return true;
  };
  if (graph::VisitComponentTree(std::size_t{0}, next, [](auto n) { return n; },
                                [&](auto n) -> auto& { return stack[n].low; }, finish)) return true;
  for (auto& frame : stack) {
    frame.node->state = Node::kRejected;
    frame.node->definition = {};
  }
  return false;
}

bool ProfileDependencies::AddCall(std::size_t id, const RecoveryEvidence::ConditionalBody::Calls& candidate,
                                  std::string_view text) {
  if (candidate.profile.empty() || candidate.targets.empty() || text.empty()) return false;
  if (profile_.empty()) profile_ = candidate.profile;
  if (profile_ != candidate.profile || !Close(id)) return false;
  const auto& replay = Definition(id);
  if (replay.targets != candidate.targets || replay.text != text) return false;
  return Add(profile_, {&id, 1});
}

bool ProfileDependencies::Add(std::string_view profile, std::span<const std::size_t> targets) {
  if (profile.empty() || targets.empty()) return false;
  if (profile_.empty()) profile_ = profile;
  if (profile != profile_) return false;
  for (auto id : targets)
    if (!Close(id)) return false;
  // Use the published order as the work queue. An earlier rejected root
  // may have closed shared descendants but never enrolled them.
  auto cursor = used_.size();
  auto enroll = [&](std::size_t id) {
    if (!std::exchange(nodes_.at(id).used, true)) used_.push_back(id);
  };
  for (auto id : targets) enroll(id);
  while (cursor < used_.size())
    for (auto id : nodes_.at(used_[cursor++]).definition.targets) enroll(id);
  return true;
}

std::map<std::size_t, ProfileDefinition> ProfileDependencies::ReleaseUsed() && {
  std::map<std::size_t, ProfileDefinition> output;
  for (auto id : used_) output.emplace(id, std::move(nodes_.at(id).definition));
  nodes_.clear();
  used_.clear();
  profile_.clear();
  return output;
}

std::optional<CodeLocation> ProcedureEntries::Locate(VirtualAddress address) {
  // Cache physical misses too, but never share a name or version between
  // aliases at one address. Do not ask for a callee solve during export.
  auto [where, fresh] = locations_.try_emplace(address.value);
  if (fresh) where->second = backend_.LocateCode(address);
  return where->second;
}

std::optional<ProcedureEntries::InitialPointer> ProcedureEntries::FindInitialPointer(VirtualAddress slot) {
  if (slot.value % 8) return {};
  auto [where, fresh] = initial_.try_emplace(slot.value);
  if (fresh) {
    const auto values = backend_.InitialCodeSlots(slot, 8, 0);
    if (values.size() == 1 && !values.front().index) {
      const auto target = values.front().target;
      where->second = InitialPointer{target, Locate(target)};
    }
  }
  return where->second;
}

EntryJumpPlan EntryJumpPlan::From(const Function& function, std::size_t owner, const EntryRegion& region,
                                  const ModuleInfo* module, ProcedureEntries& entries) {
  EntryJumpPlan plan;
  if (function.exceptions || !std::holds_alternative<VirtualAddress>(function.start)) return plan;
  const auto candidate = [&](VirtualAddress address, std::uint64_t alignment) -> std::optional<Target> {
    const auto location = entries.Locate(address);
    if (!location || location->offset || location->function == owner) return {};
    return Target{address.value, alignment, location->function};
  };
  const auto coordinate = [&](TargetLoad::TableBase base) -> std::optional<Target> {
    const auto linked = LoadCoordinate::LinkedTarget(function.start, base);
    if (!linked) return {};
    return candidate({linked->address}, linked->bias_alignment);
  };
  const auto pointer = [&](const TargetLoad& load) -> std::optional<Target> {
    if (load.index_width || !module || module->incomplete) return {};
    const auto slot = LoadCoordinate::From(function.start, load);
    if (!slot || !slot->bias_alignment || slot->address % 8) return {};
    const VirtualAddress at{slot->address};
    if (const auto* definition = module->FindPointerDefinition(at))
      return candidate(definition->definition, slot->bias_alignment);
    if (module->FindPointerSlot(at)) return {};
    const auto initial = entries.FindInitialPointer(at);
    if (!initial) return {};
    return candidate(initial->target, slot->bias_alignment);
  };
  const auto& nodes = region.target_sources.nodes;
  bool choices = false;
  for (std::size_t i = 0; i < region.stops.size(); ++i) {
    const auto& stop = region.stops[i];
    const auto* reg = std::get_if<RegisterDestination>(&stop.destination);
    if (!reg || !RestoredJump(stop, *reg)) continue;
    if (reg->target_source && *reg->target_source < nodes.size()) {
      choices = true;
      plan.sites.push_back({i, *reg->target_source});
    } else if (reg->address_expression) {
      if (auto target = coordinate(*reg->address_expression)) plan.sites.push_back({i, *target});
    } else if (reg->load) {
      if (auto target = pointer(*reg->load)) plan.sites.push_back({i, *target});
    }
  }
  if (!choices) return plan;
  PhaseArena scratch;
  const auto active = DirectTargetSources(region.target_sources, region.stops, TargetScope::kRestoredJump);
  struct Inputs {
    const std::vector<TargetSources::Node>& nodes;
    const std::vector<bool>& active;
    auto Size() const { return nodes.size(); }
    bool Includes(std::uint32_t id) const { return id < active.size() && active[id]; }
    std::size_t First(std::uint32_t id) const {
      const auto* merge = std::get_if<TargetSources::Merge>(&nodes[id]);
      return merge && !merge->inputs.empty() ? 0 : SIZE_MAX;
    }
    std::size_t Next(std::uint32_t id, std::size_t edge) const {
      return edge + 1 < std::get<TargetSources::Merge>(nodes[id]).inputs.size() ? edge + 1 : SIZE_MAX;
    }
    auto Target(std::uint32_t id, std::size_t edge) const {
      return std::get<TargetSources::Merge>(nodes[id]).inputs[edge];
    }
  };
  std::pmr::vector<unsigned char> available(nodes.size(), 0, &scratch);
  const auto known = [&](std::uint32_t id) { return id < nodes.size() && available[id]; };
  graph::VisitDenseComponents(Inputs{nodes, active}, scratch, [&](auto members, bool cycle) {
    if (cycle) return;
    const auto id = members.front();
    const auto& node = nodes[id];
    std::optional<Target> target;
    if (const auto* merge = std::get_if<TargetSources::Merge>(&node)) {
      if (!std::ranges::any_of(merge->inputs, known)) return;
    } else {
      if (const auto* base = std::get_if<TargetLoad::TableBase>(&node)) target = coordinate(*base);
      if (const auto* read = std::get_if<TargetSources::Read>(&node);
          read && read->prior_load < region.prior_loads.size())
        target = pointer(region.prior_loads[read->prior_load]);
      if (!target) return;
    }
    available[id] = 1;
    plan.order.push_back({id, target});
  });
  std::erase_if(plan.sites, [&](const Site& site) {
    const auto* source = std::get_if<std::uint32_t>(&site.destination);
    return source && !known(*source);
  });
  return plan;
}

std::optional<std::size_t> ProcedureEntries::FindPreemptible(const ReadingCall& call) {
  if (!call.preemptible || !call.address || call.symbol.empty() || call.requires_preservation ||
      DescribeBinding(call).conflicting) return {};
  const auto location = Locate(*call.address);
  const auto functions = backend_.Functions();
  if (!location || location->offset || location->function >= functions.size()) return {};
  const auto& function = functions[location->function];
  if (!function.preemptible || function.name != call.symbol) return {};
  return location->function;
}

std::optional<ProcedureEntries::Entry> ProcedureEntries::Find(const ProcedureDefinition& definition) {
  const auto location = Locate(definition.definition);
  if (!location || location->offset) return {};
  const auto functions = backend_.Functions();
  if (location->function >= functions.size()) return {};
  const auto& function = functions[location->function];
  if (function.name != definition.name &&
      !std::ranges::binary_search(function.aliases, definition.name)) return {};
  const auto& versions = function.versioned_symbols;
  const auto version = std::ranges::lower_bound(versions, definition.symbol_index, {},
                                                &VersionedSymbol::index);
  const bool matched = version != versions.end() && version->index == definition.symbol_index &&
                       version->name == definition.name && version->weak == definition.weak;
  return Entry{location->function, matched ? &*version : nullptr};
}

const ExceptionRoute* ReadingRoutes::Find(std::size_t offset) const {
  return ir::ExceptionRouteAt(routes, offset);
}

void ReadingRoutes::Visit(
    std::span<const ReadingCall> calls,
    const std::function<void(std::size_t, const ExceptionRoute*)>& visit) const {
  ir::ExceptionRouteCursor<ExceptionRoute> cursor(routes);
  for (std::size_t i = 0; i < calls.size(); ++i) {
    const auto& call = calls[i];
    if (!call.tail) visit(i, cursor.Find(call.offset));
  }
}

void ReadingRoutes::VisitWithFrames(
    std::span<const ReadingCall> calls,
    const std::function<void(std::size_t, const ExceptionRoute*, const FrameRow*)>& visit) const {
  ir::ExceptionRouteCursor<FrameRow> rows(frames);
  Visit(calls, [&](std::size_t index, const ExceptionRoute* route) {
    visit(index, route, rows.Find(calls[index].offset));
  });
}

void CheckedContinuations::WithdrawChecked(std::size_t id) {
  if (checked_.empty() || id > checked_.back()) return;
  const auto it = std::ranges::lower_bound(checked_, id);
  if (*it == id) checked_.erase(it);
}

void CheckedContinuations::ObserveChecked(std::size_t id) {
  if (!RequireCollecting()) return;
  Withdraw(requests_, id);
  Withdraw(environment_, id);
  if (checked_.empty() || id > checked_.back()) {
    checked_.push_back(id);
    return;
  }
  const auto it = std::ranges::lower_bound(checked_, id);
  if (*it != id) checked_.insert(it, id);
}

bool CheckedContinuations::Observe(std::size_t caller, const CallSummary& summary) {
  if (!RequireCollecting()) return false;
  WithdrawChecked(caller);
  Withdraw(environment_, caller);
  const auto withdraw = [&] {
    Withdraw(requests_, caller);
    return false;
  };
  if (!summary.decoded || summary.calls.empty()) return withdraw();
  for (const auto& call : summary.calls) {
    if (!call.function || *call.function == caller) return withdraw();
    const auto binding = native::ProjectBinding(call);
    if (!binding || !binding->ExactLocalEntry()) return withdraw();
    // This is a scheduling hint. Recovery re-resolves the physical site
    // and checks independence for a rebased register call. Register tails
    // still require a fixed address.
    if (binding->address != ir::AddressProof::kEncoded &&
        !(binding->address == ir::AddressProof::kDataFlow && call.address &&
          (!call.image_relative || !call.tail))) return withdraw();
  }
  auto& request = requests_[caller];
  request.pending = 0;
  auto& ids = request.callees;
  ids.clear();
  for (const auto& call : summary.calls) ids.push_back(*call.function);
  std::ranges::sort(ids);
  ids.erase(std::ranges::unique(ids).begin(), ids.end());
  return true;
}

bool CheckedContinuations::Prepare(const Backend& backend, const Emit& emit) {
  if (!RequireCollecting()) return false;
  backend_ = &backend;
  phase_ = Phase::kPublishing;
  // Wait for each pending child once. Cycles cannot bootstrap their own
  // guards. Closed callees are validated by the backend, not by this queue.
  std::vector<std::size_t> ready;
  for (auto& [id, request] : requests_) {
    for (auto child : request.callees) {
      if (auto it = requests_.find(child); it != requests_.end()) {
        it->second.users.push_back(id);
        ++request.pending;
      }
    }
    if (!request.pending) ready.push_back(id);
  }
  if ((!checked_.empty() || !environment_.empty()) && !Drain(emit, ready, true)) {
    phase_ = Phase::kConsumed;
    return false;
  }
  phase_ = Phase::kPrepared;
  return true;
}

bool CheckedContinuations::Finish(
    const Emit& emit, std::span<const std::size_t> published) && {
  if (phase_ != Phase::kPrepared) {
    phase_ = Phase::kConsumed;
    return false;
  }
  phase_ = Phase::kPublishing;
  std::vector<std::size_t> ready;
  for (auto id : published) {
    auto it = requests_.find(id);
    if (it == requests_.end() || !it->second.callees.empty() || !it->second.pending) continue;
    it->second.pending = 0;
    for (auto user : it->second.users)
      if (!--requests_.at(user).pending) ready.push_back(user);
  }
  // Published dispatch IDs already resolve through requests_. Only the
  // frozen prefix is consulted by binary search while we drain their users.
  const bool success = Drain(emit, ready, false);
  phase_ = Phase::kConsumed;
  return success;
}

bool CheckedContinuations::Drain(
    const Emit& emit, std::vector<std::size_t>& ready, bool preparing) {
  const auto initial = checked_.size();
  while (!ready.empty()) {
    const auto id = ready.back();
    ready.pop_back();
    auto& request = requests_.at(id);
    std::erase_if(request.callees, [&](auto child) {
      if (auto it = requests_.find(child); it != requests_.end())
        return it->second.pending != 0;
      return !std::binary_search(checked_.begin(), checked_.begin() + initial, child) &&
             !environment_.contains(child);
    });
    if (request.callees.empty()) continue;
    auto source = backend_->RecoverChecked(id, request.callees);
    if (phase_ != Phase::kPublishing) return false;
    if (!source || source->dependencies.empty()) continue;
    // A backend may narrow the dependency set, but cannot introduce
    // an unseen or unguarded target, even when the numeric ID exists.
    if (!std::ranges::is_sorted(source->dependencies) ||
        !std::ranges::includes(request.callees, source->dependencies)) return false;
    // Emit each environment guard only after a real caller accepted
    // that dependency. Zero marks an already published nonempty body.
    for (auto child : source->dependencies) {
      auto it = environment_.find(child);
      if (it == environment_.end() || !it->second) continue;
      auto guard = backend_->RenderEnvironmentReturn(child, it->second);
      if (phase_ != Phase::kPublishing) return false;
      if (!guard || !emit(child, *guard) || phase_ != Phase::kPublishing) return false;
      it->second = 0;
      if (preparing) checked_.push_back(child);
    }
    if (!emit(id, *source) || phase_ != Phase::kPublishing) return false;
    if (preparing) checked_.push_back(id);
    for (auto user : request.users)
      if (!--requests_.at(user).pending) ready.push_back(user);
  }
  if (checked_.size() != initial) std::ranges::sort(checked_);
  return true;
}

BindingDescription DescribeBinding(const ReadingCall& call) {
  const auto facts = native::ProjectBinding(call);
  if (!facts) return {"unknown", "unknown", "unknown", "conflict", "unknown", "unknown", true};
  using Proof = ir::AddressProof;
  return {facts->source == ir::TargetSource::kIndirect ? "indirect" : "direct",
          facts->first_hop == ir::TargetOwner::kInternal ? "internal" : "unknown",
          facts->ExactTransfer() ? "exact" :
          facts->address == Proof::kConditionalDataFlow ? "conditional" : "unknown",
          facts->address == Proof::kRelocation ? "relocation"
          : facts->address == Proof::kDataFlow || facts->address == Proof::kConditionalDataFlow
              ? "register_dataflow"
          : facts->source == ir::TargetSource::kDirect ? "encoded_displacement" : "unresolved",
          facts->implementation == ir::Implementation::kPreemptible ? "preemptible"
          : facts->implementation == ir::Implementation::kLocalEntry ? "local_entry" : "unknown",
          facts->linkage == ir::TargetOwner::kExternal ? "external" : "unknown"};
}

std::optional<UnboundCallSite> DescribeUnboundCall(const Failure& failure, const CallSummary& summary) {
  if (!summary.decoded || failure.stage != Stage::kControl) return {};
  const bool preemptible = failure.reason == "preemptible_call_target";
  const bool tail = failure.reason == "external_target";
  if (!preemptible && !tail && failure.reason != "unresolved_call_target") return {};
  std::optional<UnboundCallSite> site;
  for (std::size_t i = 0; i < summary.calls.size(); ++i) {
    const auto& call = summary.calls[i];
    if (call.offset != failure.offset) continue;
    if (site || call.preemptible != preemptible || (!preemptible && call.tail != tail)) return {};
    const auto facts = native::ProjectBinding(call);
    if (!facts || !facts->ExactTransfer() || facts->ExactLocalEntry()) return {};
    using enum ir::CallIndirection;
    switch (facts->indirection) {
      case kImport: site = UnboundCallSite{i, "import"}; break;
      case kDefinition: site = UnboundCallSite{i, "image_definition"}; break;
      case kResolver: site = UnboundCallSite{i, "resolver_result"}; break;
      case kNone: site = UnboundCallSite{i, preemptible ? "preemptible" : "transfer_only"}; break;
    }
  }
  return site;
}

bool IsOpenTableCall(const CallSummary& summary, const EntryStop& stop) {
  const auto* reg = std::get_if<RegisterDestination>(&stop.destination);
  if (!summary.decoded || stop.kind != EntryStop::Kind::kCall || !reg ||
      reg->authenticated || reg->entry_register || !reg->load || !reg->load->index_width)
    return false;
  // RecoverDispatch admits one indirect site. Reject ambiguity before
  // requesting candidates, including another invocation via the same register.
  const ReadingCall* site = nullptr;
  for (const auto& call : summary.calls) {
    if (!call.target_register && call.offset != stop.offset) continue;
    if (site || call.offset != stop.offset || call.tail || call.image_relative ||
        call.target_register != reg->number) return false;
    site = &call;
  }
  // An indexed load cannot corroborate a full-width entry value at
  // the same request. Do not substitute a table for that callback.
  if (!site || site->target_input) return false;
  const auto binding = native::ProjectBinding(*site);
  return binding && binding->ReadsTarget() && binding->address == ir::AddressProof::kUnknown;
}

// An absent prefix leaves independent SSA evidence usable. Conflicting
// observations at the same physical site invalidate the nomination.
struct CallbackPrefix {
  const RegisterDestination* target = nullptr;
};

static std::optional<CallbackPrefix> ResolveCallbackPrefix(
    const Failure& failure, std::span<const EntryStop> stops, EntryStop::Kind kind) {
  if (failure.stage != Stage::kControl || failure.reason != "unproven_register_target") return {};
  CallbackPrefix prefix;
  for (const auto& stop : stops) {
    if (stop.offset != failure.offset) continue;
    const auto* reg = std::get_if<RegisterDestination>(&stop.destination);
    if (prefix.target || stop.kind != kind || !reg || reg->authenticated ||
        (reg->entry_register && reg->load)) return {};
    if (const auto& origin = failure.call_origin)
      if (origin->target_register != reg->number ||
          (reg->entry_register && origin->entry_register != *reg->entry_register)) return {};
    prefix.target = reg;
  }
  return prefix;
}

// The prefix only nominates a register for a runtime guard. Do not turn
// the original branch into a call edge or publish a return convention.
std::optional<CallbackSite> BindJumpCallback(const CallSummary& summary, const Failure& failure,
                                             std::span<const EntryStop> stops) {
  if (!summary.decoded || !summary.calls.empty()) return {};
  const auto prefix = ResolveCallbackPrefix(failure, stops, EntryStop::Kind::kJump);
  if (!prefix || !prefix->target) return {};
  const auto& reg = *prefix->target;
  if (reg.frame != ExitFrame::kRestored || !reg.entry_register) return {};
  return CallbackSite{{}, *reg.entry_register, CallbackSite::Scope::kPrefix,
                      {failure.offset, reg.number, true}};
}

std::optional<CallbackSite> BindCallbackSite(const CallSummary& summary, const Failure& failure,
                                             std::span<const EntryStop> stops,
                                             std::optional<FrameCallbackCandidate> frame_candidate) {
  if (!summary.decoded || summary.calls.empty()) return {};
  const auto prefix = ResolveCallbackPrefix(failure, stops, EntryStop::Kind::kCall);
  if (!prefix) return {};
  std::optional<CallbackSite> site;
  for (std::size_t i = 0; i < summary.calls.size(); ++i) {
    const auto& call = summary.calls[i];
    if (call.offset != failure.offset) continue;
    const auto binding = native::ProjectBinding(call);
    if (site || !binding || !binding->ReadsTarget() || binding->address != ir::AddressProof::kUnknown)
      return {};
    std::optional<unsigned> slot;
    if (const auto& origin = failure.call_origin) {
      if (origin->target_register != call.target_register) return {};
      slot = origin->entry_register;
    }
    if (const auto* reg = prefix->target) {
      if (call.tail || reg->number != call.target_register) return {};
      if (reg->entry_register) slot = reg->entry_register;
    }
    using Scope = CallbackSite::Scope;
    auto scope = failure.call_origin ? Scope::kNormal : Scope::kPrefix;
    if (frame_candidate && !call.tail && frame_candidate->offset == call.offset) {
      const auto& origin = frame_candidate->origin;
      if (origin.target_register != call.target_register ||
          (slot && *slot != origin.entry_register)) return {};
      if (!slot) {
        slot = origin.entry_register;
        scope = frame_candidate->requires_disjoint_field_stores ?
            Scope::kIsolatedFrame : Scope::kPreservedFrame;
      }
    }
    // The sealed SSA observation is a veto, never a replacement for the
    // independent witness or a reason to weaken its frame assumptions.
    if (!slot || (call.target_input && *slot != *call.target_input)) return {};
    // The prefix alone says nothing about a second visit. Reuse the
    // normal closure only after all origin witnesses agree at this site.
    if (scope == Scope::kNormal && call.target_input && !call.input_requires_preservation &&
        !summary.open_control && !summary.incomplete_continuation)
      scope = Scope::kBeforeResumption;
    site = CallbackSite{i, *slot, scope, {call.offset, *call.target_register, call.tail}};
  }
  return site;
}

static EntryGuarantees ProjectGuarantees(ir::CallContract facts) {
  using Guarantee = ir::CallGuarantee;
  return {facts.Proves(Guarantee::kReturnConvention), facts.Proves(Guarantee::kPreservesCallerFrame),
          facts.Proves(Guarantee::kNoMemoryRead), facts.Proves(Guarantee::kNoMemoryWrite),
          facts.Proves(Guarantee::kNoThrow), facts.Proves(Guarantee::kNoFault),
          facts.Proves(Guarantee::kNoNormalReturn), facts.Proves(Guarantee::kTerminates)};
}

}  // namespace abcd::artifact

namespace abcd::native {
using artifact::ProjectGuarantees;
using artifact::Stage;

const artifact::VirtualAddress* CallIndex::DispatchEntry(std::size_t id) const {
  if (id >= functions_.size()) return nullptr;
  const auto& fn = functions_[id];
  const auto* address = std::get_if<artifact::VirtualAddress>(&fn.start);
  if (!address || fn.preemptible || !fn.refusal.empty() || fn.fragmented_instructions ||
      fn.exceptions || fn.code.size() > UINT64_MAX - address->value) return nullptr;
  return OwnsEntry(id, {0, address->value}) ? address : nullptr;
}

static bool DispatchDestination(bool forwards, artifact::VirtualAddress caller, std::size_t size,
                                artifact::VirtualAddress destination) {
  return !forwards || destination.value < caller.value || destination.value - caller.value >= size;
}

bool CallIndex::ValidateDispatch(
    const artifact::DispatchSite& request, const artifact::GuardedDispatch& body,
    std::size_t caller, std::span<const std::size_t> candidates,
    std::span<const std::size_t> checked, std::span<const artifact::DispatchProposal> additional) const {
  const auto image = functions_;
  if (!summaries_ || model_ != AddressModel::kFixed || !request.Accepts(body) ||
      caller >= image.size() || body.text.empty() || body.caller != caller ||
      body.image.data() != image.data() || body.image.size() != image.size() ||
      body.additional_sites.size() != additional.size()) return false;
  const auto* start = DispatchEntry(caller);
  if (!start || !image[caller].calls.empty()) return false;
  // Direct calls may also delegate to a checked entry. Every dependency,
  // including these, must have been published before this dispatch.
  const auto& dependencies = body.checked_dependencies;
  for (std::size_t i = 0; i < dependencies.size(); ++i) {
    const auto id = dependencies[i];
    if (id >= image.size() || id == caller || (i && dependencies[i - 1] >= id) ||
        !DispatchEntry(id) || !std::ranges::binary_search(checked, id)) return false;
  }
  PhaseArena scratch;
  std::pmr::vector<std::size_t> ordered(&scratch);
  const auto valid = [&](const auto& group, std::span<const std::size_t> ids,
                         std::span<const artifact::DispatchTarget> targets) {
    if (targets.empty() || ids.empty() || group.offset >= image[caller].code.size()) return false;
    // Forwarding already supplies ordered IDs. Table slots retain physical
    // order and duplicates, so index only that case in lexical scratch.
    if (targets.size() > 1 && !std::ranges::is_sorted(ids)) {
      ordered.assign(ids.begin(), ids.end());
      std::ranges::sort(ordered);
      ids = ordered;
    }
    const ir::CallTargets<artifact::DispatchTarget> emitted{targets, ir::TargetEvidence::kCandidates};
    const artifact::DispatchTarget* previous = nullptr;
    const auto verified = emitted.VerifyGuards([&](const auto& arm) -> std::optional<ir::CallContract> {
      const auto id = arm.function;
      const bool proposed = targets.size() == 1 ? std::ranges::find(ids, id) != ids.end()
                                                : std::ranges::binary_search(ids, id);
      if (id >= image.size() || id == caller || !proposed ||
          (previous && previous->address >= arm.address)) return std::nullopt;
      const auto* address = DispatchEntry(id);
      if (!address || address->value != arm.address ||
          !DispatchDestination(request.tail && group.offset == request.offset, *start,
                               image[caller].code.size(), *address) ||
          arm.checked_return != std::ranges::binary_search(checked, id) ||
          (arm.checked_return && !std::ranges::binary_search(dependencies, id))) return std::nullopt;
      // Re-read only the closed slot. A cold, withdrawn or pending
      // summary cannot be repaired by the proposed arm or a new solve.
      ir::CallContract facts;
      if (!arm.checked_return) {
        facts = summaries_[id].load(std::memory_order_acquire).Contract();
        if (!facts.Proves(ir::CallGuarantee::kReturnConvention)) return std::nullopt;
      }
      if (ProjectGuarantees(facts) != arm.on_match) return std::nullopt;
      previous = &arm;
      return facts;
    });
    return verified && ProjectGuarantees(verified->OnMatch()) == group.on_match;
  };
  if (!valid(body, candidates, body.targets)) return false;
  for (std::size_t i = 0; i < additional.size(); ++i) {
    const auto& proposal = additional[i];
    const auto& group = body.additional_sites[i];
    if (group.offset == request.offset || group.offset != proposal.offset ||
        (i && additional[i - 1].offset >= group.offset) ||
        group.target_register != proposal.target_register ||
        group.offset >= image[caller].code.size()) return false;
    const auto targets = body.AdditionalTargets(i);
    if (targets.empty()) return false;
    if (const auto* owner = std::get_if<std::size_t>(&group.arms)) {
      // The accessor admits only an earlier, independently verified owner.
      const auto ids = *owner ? additional[*owner - 1].candidates : candidates;
      const auto facts = *owner ? body.additional_sites[*owner - 1].on_match : body.on_match;
      if (group.on_match != facts) return false;
      if (ids.data() == proposal.candidates.data() && ids.size() == proposal.candidates.size())
        continue;
    }
    if (!valid(group, proposal.candidates, targets)) return false;
  }
  return true;
}

std::optional<ir::CallBinding> ProjectBinding(const artifact::ReadingCall& call) {
  // The current SSA projects either an incoming identity or an address
  // for a target read. A stale identity must not decorate an exact entry.
  if (call.input_requires_preservation && !call.target_input) return {};
  if (call.target_input && (!call.target_register || call.address || call.section_target ||
                            !call.symbol.empty())) return {};
  const bool local = call.function.has_value() || call.preemptible;
  const bool procedure = call.imported || call.procedure_definition || call.procedure_resolver;
  if ((call.section_target && (call.address || call.image_relative)) ||
      (call.function && call.preemptible) || (local && !call.address && !call.section_target) ||
      (procedure && (local || !call.address || !call.symbol.empty())) ||
      (call.imported && call.procedure_definition) ||
      (call.procedure_resolver && (call.imported || call.procedure_definition))) return {};
  ir::CallBinding facts{call.target_register ? ir::TargetSource::kIndirect : ir::TargetSource::kDirect};
  if (call.requires_preservation) {
    if (!call.target_register || local || procedure || call.relocation ||
        !call.symbol.empty() || (!call.address && !call.section_target)) return {};
    facts.address = ir::AddressProof::kConditionalDataFlow;
    return facts;
  }
  if (const auto* fixup = call.relocation) {
    if (call.target_register || !call.section_target || fixup->offset != call.offset ||
        fixup->tail != call.tail || fixup->target.section != call.section_target->section ||
        fixup->target.offset != call.section_target->offset) return {};
    facts.address = ir::AddressProof::kRelocation;
  } else if (call.address || call.section_target) {
    facts.address = call.target_register ? ir::AddressProof::kDataFlow : ir::AddressProof::kEncoded;
  }
  if (local || procedure) facts.first_hop = ir::TargetOwner::kInternal;
  if (call.imported) {
    facts.linkage = ir::TargetOwner::kExternal;
    facts.indirection = ir::CallIndirection::kImport;
  } else if (call.procedure_definition) facts.indirection = ir::CallIndirection::kDefinition;
  else if (call.procedure_resolver) facts.indirection = ir::CallIndirection::kResolver;
  else if (call.preemptible) facts.implementation = ir::Implementation::kPreemptible;
  else if (call.function) facts.implementation = ir::Implementation::kLocalEntry;
  return facts;
}

// An entry identity may be forwarded to a different target register.
// The hardwired zero operand can issue a request but never carries an input.
static bool CanForwardTarget(const RegisterRoles& roles, unsigned target, std::uint64_t input) {
  return target < roles.size && target != roles.zero && input < roles.size && input != roles.zero;
}

// Only BindOpenTransfer publishes an executable PC. The reading projection
// borrows the same operand validation without publishing a runtime request.
static std::optional<OpenTransfer> MatchTransfer(
    std::span<const Point> graph, std::size_t site, const artifact::ReadingCall& call,
    std::uint64_t base, const RegisterRoles& roles, bool image_relative) {
  if (site >= graph.size() || graph[site].Word(site) > (UINT64_MAX - base) / 4 ||
      call.image_relative != image_relative || call.section_target || call.relocation) return {};
  const auto view = ProjectCall(graph[site], site);
  const auto binding = ProjectBinding(call);
  if (!view || !binding || !view->MatchesReturningTransfer(call.offset, binding->source, call.tail) ||
      call.function.has_value() != binding->ExactLocalEntry()) return {};
  const auto& op = view->inputs.operation;
  if (call.target_input && (!call.target_register ||
      !CanForwardTarget(roles, *call.target_register, *call.target_input))) return {};
  if (op.AuthenticatesTarget() || op.relocated_call || (op.symbolic_pc && !image_relative)) return {};
  if (!view->MatchReads(call.target_register ? 1u : 0u, [&](auto, TransferOperand input) {
        return !input.stack && input.reg < roles.size &&
               (input.reg != roles.zero || (!call.tail && !call.address && !call.function &&
                 !call.imported && call.symbol.empty())) &&
               call.target_register == input.reg;
      })) return {};
  OpenTransfer event{base + call.offset, {}, {}};
  if (call.target_register) {
    event.target = *call.target_register;
  } else {
    const auto address = detail::RelativeTarget(event.pc, op.displacement);
    if (!address || !call.address || *address != call.address->value) return {};
    event.target = *call.address;
  }
  if (!call.tail) {
    // A lexical successor alone cannot prove the architectural resume PC.
    if (event.pc > UINT64_MAX - 4 ||
        site + 1 >= graph.size() || !graph[site + 1].operation ||
        graph[site + 1].Word(site + 1) != graph[site].Word(site) + 1) return {};
    event.resume = event.pc + 4;
  }
  return event;
}

std::optional<OpenTransfer> BindOpenTransfer(std::span<const Point> graph, std::size_t site,
                                             const artifact::ReadingCall& call,
                                             std::uint64_t base, const RegisterRoles& roles, bool image_relative) {
  return MatchTransfer(graph, site, call, base, roles, image_relative);
}

bool ReadingOrigins::MatchesCall(std::span<const Point> graph, std::size_t site,
                                 const artifact::ReadingCall& call, const RegisterRoles& roles) const {
  // Share the physical transfer contract, not the adapter's proof. A
  // reading may survive rejection of an unrelated executable step.
  if (!MatchTransfer(graph, site, call, base, roles, image_relative))
    return false;
  if (!call.function) return true;
  // A resolved indirect call still reads its register. The local entry
  // may additionally supply argument annotations, never a replacement PC.
  if (*call.function >= functions.size() || !call.address) return false;
  const auto& entry = functions[*call.function];
  const auto* address = std::get_if<artifact::VirtualAddress>(&entry.start);
  return address && address->value == call.address->value && !entry.preemptible &&
         entry.name == call.symbol;
}

// Preserve the compact atomic for ordinary calls. A tagged slot refers to
// one immutable, closed ABI proof and its facts, never to a mutable frame.
// Pages and records are installed once and reclaimed with this call index.
struct CallIndex::ProofDirectory {
  struct Record {
    Published abi;
    // All-wide value arguments need no extra storage. Other signatures
    // publish both masks with the same revision as the address layout.
    std::uint16_t narrow, references;
    std::uint32_t preserved_writes;
    std::vector<artifact::ParameterLayout> parameters;
    std::vector<artifact::ElementLayout> elements;
    std::optional<detail::IntegerCallFacts> integers;
    std::vector<ParameterWriteRanges> parameter_writes;
    std::unique_ptr<const artifact::MappingRequest> mapping;
  };
  static constexpr std::size_t page_size = 64;
  struct Page {
    std::array<std::atomic<const Record*>, page_size> entries{};
    ~Page() {
      for (const auto& entry : entries) delete entry.load(std::memory_order_relaxed);
    }
  };
  std::size_t count;
  std::unique_ptr<std::atomic<Page*>[]> pages;

  explicit ProofDirectory(std::size_t size)
      : count(size / page_size + (size % page_size != 0)),
        pages(std::make_unique<std::atomic<Page*>[]>(count)) {}
  ~ProofDirectory() {
    for (std::size_t i = 0; i < count; ++i) delete pages[i].load(std::memory_order_relaxed);
  }
  const Record& Install(std::size_t id, Published proof, std::uint16_t narrow, std::uint16_t references,
                        std::uint32_t preserved_writes,
                        const Source& source,
                        const std::optional<detail::IntegerCallFacts>& integers,
                        std::vector<ParameterWriteRanges> parameter_writes) {
    auto& slot = pages[id / page_size];
    auto* page = slot.load(std::memory_order_acquire);
    if (!page) {
      auto fresh = std::make_unique<Page>();
      if (slot.compare_exchange_strong(page, fresh.get(), std::memory_order_acq_rel))
        page = fresh.release();
    }
    auto& entry = page->entries[id % page_size];
    auto* record = entry.load(std::memory_order_acquire);
    if (!record) {
      std::unique_ptr<const artifact::MappingRequest> mapping;
      if (proof.Status() == Summary::kTailEnvironment) {
        auto request = source.mapping_requests.front();
        if (!request.origin) request.origin = artifact::MappingRequest::Origin{id, request.offset};
        mapping = std::make_unique<const artifact::MappingRequest>(request);
      }
      auto fresh = std::make_unique<const Record>(
          Record{proof, narrow, references, preserved_writes, source.parameter_layouts,
                 source.element_layouts, integers, std::move(parameter_writes), std::move(mapping)});
      if (entry.compare_exchange_strong(record, fresh.get(), std::memory_order_acq_rel))
        record = fresh.release();
    }
    return *record;
  }
  const Record& Get(std::size_t id) const {
    // An acquire load of the extended tag precedes both of these loads.
    const auto* page = pages[id / page_size].load(std::memory_order_relaxed);
    return *page->entries[id % page_size].load(std::memory_order_relaxed);
  }
};

CallIndex::~CallIndex() = default;
CodeBase FunctionCodeBase(const artifact::Function& fn, std::size_t index, AddressModel model) {
  if (auto* section = std::get_if<artifact::SectionOffset>(&fn.start)) {
    if (section->section && fn.code.size() <= UINT64_MAX - section->offset)
      return FunctionBase{index};
  } else if (model == AddressModel::kFixed)
    return std::get<artifact::VirtualAddress>(fn.start);
  else if (model == AddressModel::kRebased)
    return FunctionBase{index};
  return {};
}

CallIndex::CallIndex(CallIndex&&) noexcept = default;
CallIndex& CallIndex::operator=(CallIndex&&) noexcept = default;

CallIndex::CallIndex(std::span<const artifact::Function> functions,
                     AddressModel model, Target target, Solver solve, ScalarConvention reading,
                     std::span<const artifact::EntryWindow> entry_windows, ProcedureLookup procedures)
    : functions_(functions), entry_windows_(entry_windows), model_(model), target_(target), solve_(solve),
      reading_(reading), procedures_(std::move(procedures)) {
  addresses_.reserve(functions.size());
  for (std::size_t i = 0; i < functions.size(); ++i) {
    const auto& address = functions[i].start;
    if (auto* section = std::get_if<artifact::SectionOffset>(&address)) {
      if (section->section)
        addresses_.push_back({{section->section, section->offset}, i});
    } else if (model_ != AddressModel::kSections)
      addresses_.push_back(
          {{0, std::get<artifact::VirtualAddress>(address).value}, i});
  }
  if (addresses_.empty()) return;
  auto less = [](const auto& a, const auto& b) {
    return a.location < b.location;
  };
  if (!std::is_sorted(addresses_.begin(), addresses_.end(), less))
    std::sort(addresses_.begin(), addresses_.end(), less);
  std::uint64_t end = 0;
  for (std::size_t i = 0; i < addresses_.size(); ++i) {
    auto& entry = addresses_[i];
    const auto size = functions[entry.index].code.size();
    // One validation per immutable range, including synthetic inputs
    // that have not passed through a format parser or the flow decoder.
    std::uint64_t prior_end = 0;
    for (const auto& data : functions[entry.index].embedded_data) {
      if (data.begin < prior_end || data.begin >= data.end || data.end > size) {
        entry.valid_data_ranges = false;
        break;
      }
      prior_end = data.end;
    }
    const auto [domain, start] = entry.location;
    if (i && addresses_[i - 1].location.first != domain) end = 0;
    if (start < end || (i && addresses_[i - 1].location == entry.location)) {
      entry.ambiguous = true;
      addresses_[i - 1].ambiguous = true;
    }
    if (size > UINT64_MAX - start) {
      entry.ambiguous = true;
      end = UINT64_MAX;
    } else
      end = std::max(end, start + size);
  }
  summaries_ = std::make_unique<std::atomic<Published>[]>(functions.size());
  proofs_ = std::make_unique<ProofDirectory>(functions.size());
}

namespace {
Failure UnboundRegisterTarget(const Point& point, std::size_t site, const RegisterFacts& reads,
                              const RegisterFacts::Read* target, artifact::RecoveryEvidence* observation,
                              std::uint32_t guard_inputs) {
  using Purpose = RegisterFacts::Purpose;
  if (target && target->value % 4)
    return Failure{point.Word(site) * 4, "misaligned_target", Stage::kControl};
  Failure failure{point.Word(site) * 4, "unproven_register_target", Stage::kControl};
  const auto reg = static_cast<std::uint8_t>(point.operation->left);
  if (const auto entry = reads.At(site, Purpose::kEntryTarget)) {
    failure.call_origin = artifact::IndirectCallOrigin{reg, static_cast<std::uint8_t>(*entry)};
  } else if (observation && guard_inputs) {
    auto slot = reads.At(site, Purpose::kFrameCallbackInput);
    const bool isolated = !slot;
    if (isolated) slot = reads.At(site, Purpose::kIsolatedFrameCallbackInput);
    if (slot && *slot < 32 && (guard_inputs & (1u << *slot)))
      observation->frame_callback_candidate = artifact::FrameCallbackCandidate{
          failure.offset, {reg, static_cast<std::uint8_t>(*slot)}, isolated};
  }
  return failure;
}

// Calls never add local successors. Once all local edges are known, use
// the same SSA definitions and solved facts as the ABI stack projection.
std::optional<Failure> ResolveSealedCalls(Flow& flow,
                                          const Target& target,
                                          CallDomain domain, artifact::RecoveryEvidence* observation,
                                          std::uint32_t guard_inputs, std::size_t* first_deferred,
                                          std::vector<RegisterFacts::Read>& report_only,
                                          bool checked_root) {
  const bool collect_partial = observation != nullptr;
  const auto& roles = target.roles;
  if (!roles.Valid() || roles.size > 32)
    return Failure{0, "invalid_register_roles", Stage::kControl};
  // Published call summaries describe the low eight argument slots. Capture
  // possible copies now, before resolving the other callees and their uses.
  // A single BLR may pass an address inside this frame. Its target proof
  // and pre-clobber argument origins must come from the same SSA walk.
  // Before binding a register target any argument may be its index.
  // The address-copy filter excludes literal integers, so request all
  // ABI slots when a frame address could accompany a constant index.
  const auto copies = flow.derives_stack ? UINT8_MAX
                      : flow.calls.size() > 1 ? flow.ArgumentDefinitions(UINT8_MAX) & UINT8_MAX
                      : checked_root ? flow.ArgumentDefinitions(0) & UINT8_MAX : 0u;
  const auto environment = flow.boundaries.needs_selector ? target.environment.registers : 0u;
  domain.project_frame_candidate = observation && guard_inputs && domain.fixed &&
                                   (flow.calls.size() > 1 || flow.leaders > 1);
  auto reads = ProveRegisterReads(flow, roles, domain, copies, {}, environment);
  for (auto i : flow.calls) {
    auto& point = flow.graph[i];
    auto& op = *point.operation;
    if (!op.register_target) continue;
    const auto* read = reads.Find(i, RegisterFacts::Purpose::kCallTarget);
    if (!read || read->value % 4) {
      // A target defect belongs to the invocation, not to decoding.
      // Keep it unbound until the normal frontier demands this site.
      if (first_deferred && i != flow.calls.front()) {
        point.target = SIZE_MAX;
        if (*first_deferred == SIZE_MAX) *first_deferred = i;
        continue;
      }
      auto failure = UnboundRegisterTarget(point, i, reads, read, observation,
                                           domain.project_frame_candidate ? guard_inputs : 0);
      if (collect_partial && flow.calls.size() > 1) flow.sealed_reads.emplace(std::move(reads));
      else if (collect_partial && (failure.call_origin ||
                                   reads.Find(i, RegisterFacts::Purpose::kTargetLoad) ||
                                   reads.Find(i, RegisterFacts::Purpose::kPreservedTargetLoad)))
        report_only = std::move(reads.reads);
      return failure;
    }
    op.value = read->value;
    point.independent_target = read->independent_target;
    point.target = SIZE_MAX;  // Register address available, entry not yet bound.
    point.target_observed = true;
  }
  if ((first_deferred && *first_deferred != SIZE_MAX) || flow.NeedsRegisterFacts() || copies ||
      environment || (collect_partial && flow.calls.size() > 1))
    flow.sealed_reads.emplace(std::move(reads));
  else if (collect_partial)
    report_only = std::move(reads.reads);
  return {};
}

// Discovery precedes the sealed SSA projection. Share its flag arithmetic,
// but consume only values independently known on every incoming edge.
detail::FlagSet DiscoveryFlags(const Operation& op, const RegisterRoles& roles,
                               detail::FlagSet prior, std::optional<std::uint64_t> left,
                               std::optional<std::uint64_t> right,
                               std::optional<std::uint64_t> difference) {
  using namespace detail;
  if (op.op == Op::kWriteFlags)
    return left ? Tuple(static_cast<unsigned>(*left >> 28)) : UINT16_MAX;
  if (UpdatesFlags(op.op)) {
    if (op.op == Op::kEvaluateFlags && op.field.width != 8 && op.field.width != 16)
      return UINT16_MAX;
    return UpdateFlags(op, prior, left);
  }
  const bool compare = ConditionalCompare(op.op);
  const bool carry = UsesCarry(op.op);
  if (compare || carry) {
    if (!op.GeneralData() || op.left_view != RegisterView::kGeneral ||
        (op.bits != 32 && op.bits != 64) || op.condition >= conditions.size() ||
        op.left_stack || op.right_stack || op.left_extension.width || op.right_extension.width ||
        op.distance || (op.immediate && !compare)) return UINT16_MAX;
  } else if (!ScalarTransfer::Describe(op, roles)) {
    return UINT16_MAX;
  }
  if (ScalarTransfer::CancelsInputs(op)) left = right = 0;
  if (op.op == Op::kAnd || op.op == Op::kAndNot) {
    if (left && right) {
      const auto value = ScalarTransfer::Evaluate(op, *left, *right);
      return LogicalFlags(op.bits, value, value);
    }
    auto possible = left.value_or(UINT64_MAX);
    if (right) {
      const auto mask = ScalarTransfer::RightOperand(op, *right);
      possible &= op.op == Op::kAnd ? mask : ~mask;
    }
    return LogicalFlags(op.bits, 0, possible);
  }
  const auto test = carry ? conditions[2] : compare ? conditions[op.condition] : UINT16_MAX;
  if (compare && !(prior & test)) return Tuple(op.fallback_flags);
  return ArithmeticFlagSet(op, left, right, prior & test, prior & ~test, difference).value_or(UINT16_MAX);
}

// Structural walks retain both successors. An empty intersection cannot
// establish which arm of a later selection supplies the result.
detail::FlagSet StructuralFlags(const Operation& op, ir::FlowEdgeKind edge, detail::FlagSet prior) {
  if (op.op != Op::kConditional) return prior;
  prior &= detail::BranchFlags(op.condition, edge == ir::FlowEdgeKind::kTaken);
  return prior ? prior : UINT16_MAX;
}

using detail::TranslatedWord;

// Every feasible arm must agree in both bits and load-bias coefficient.
std::optional<TranslatedWord> SelectWord(const Operation& op, detail::FlagSet flags,
                                       std::optional<std::uint64_t> left,
                                       std::optional<std::uint64_t> right,
                                       bool left_relative, bool right_relative) {
  if (!flags) return {};
  const bool yes = flags & detail::BranchFlags(op.condition, true);
  const bool no = flags & detail::BranchFlags(op.condition, false);
  const auto mask = op.bits == 32 ? std::uint64_t{UINT32_MAX} : UINT64_MAX;
  if ((yes && (!left || (left_relative && op.bits != 64))) ||
      (no && (!right || (right_relative && !detail::SelectPreservesBase(op)))) ||
      (yes && no && (left_relative != right_relative ||
                     (*left & mask) != detail::SelectAlternative(op, *right)))) return {};
  return TranslatedWord{yes ? *left & mask : detail::SelectAlternative(op, *right),
                        yes ? left_relative : right_relative};
}

// A reaching writer and the set of possible NZCV tuples are independent
// facts. Distinct definitions can still agree on the selection outcome.
void ProveSelectionFlags(const Flow& flow, const RegisterRoles& roles,
                         std::vector<artifact::TargetBaseSelection>& selections) {
  if (selections.empty()) return;
  struct State {
    detail::FlagSet possible = UINT16_MAX;
    std::optional<std::size_t> writer{};
  };
  const auto join = [](State& current, const State& incoming) {
    if (!incoming.possible) return JoinResult{};
    if (!current.possible) {
      current = incoming;
      return JoinResult{true};
    }
    const auto before = current;
    current.possible |= incoming.possible;
    if (current.writer != incoming.writer) current.writer.reset();
    return JoinResult{current.possible != before.possible || current.writer != before.writer};
  };
  PhaseArena scratch;
  std::pmr::map<std::size_t, artifact::TargetBaseSelection*> requested(&scratch);
  for (auto& item : selections) requested.emplace(item.offset, &item);
  const auto transfer = [&](std::size_t site, const Operation& op, State& state) -> std::string_view {
    if (!state.possible) return {};
    if (op.op == Op::kCall || op.EnvironmentTransfer()) {
      state = {};
      return {};
    }
    const auto offset = flow.graph[site].Word(site) * 4;
    if (detail::Selects(op.op) && op.condition < detail::conditions.size()) {
      if (const auto it = requested.find(offset); it != requested.end()) {
        auto& item = *it->second;
        // A later predecessor can invalidate either observation.
        item.flags_offset = state.writer;
        item.condition_holds.reset();
        const auto yes = state.possible & detail::conditions[op.condition];
        if (!yes || yes == state.possible) item.condition_holds = yes != 0;
      }
    }
    if (op.flags) {
      const auto operand = [&](unsigned reg, bool stack) -> std::optional<std::uint64_t> {
        if (!stack && reg == roles.zero) return 0;
        return {};
      };
      state.possible = DiscoveryFlags(op, roles, state.possible, operand(op.left, op.left_stack),
          op.immediate ? std::optional{op.value} : operand(op.right, op.right_stack), {});
      state.writer = offset;
    }
    return {};
  };
  const auto edge = [](const Operation& op, ir::FlowEdgeKind kind, State& state) {
    if (op.op == Op::kConditional)
      state.possible &= detail::BranchFlags(op.condition, kind == ir::FlowEdgeKind::kTaken);
  };
  // Unlike discovery we have a sealed graph. Empty edges stay empty,
  // including across flag writes, and cannot establish a vacuous proof.
  (void)detail::Propagate(flow, State{}, join, transfer, Stage::kControl, nullptr, edge);
  std::erase_if(selections, [](const auto& item) {
    return !item.when_true && !item.when_false && !item.flags_offset && !item.condition_holds;
  });
}

using RegisterWords = std::array<std::uint64_t, 32>;
static std::uint32_t CommonWords(std::uint32_t common, const RegisterWords& left,
                                 const RegisterWords& right) {
  for (auto bits = common; bits; bits &= bits - 1) {
    const auto reg = std::countr_zero(bits);
    if (left[reg] != right[reg]) common &= ~(std::uint32_t{1} << reg);
  }
  return common;
}

// In movable images a known word is either a translation-invariant integer
// or a relative address. Only the latter may bind a transfer.
struct RegisterTargets {
  std::array<std::uint64_t, 32> address{};
  detail::FlagSet flags = UINT16_MAX;
  // Raw and signed targets are disjoint. Scalar arithmetic only sees raw
  // addresses. A signing site carries a dependency on its live modifier.
  std::uint32_t known = 0;
  std::uint32_t integers = 0;  // Meaningful only for known raw words.
  std::uint32_t signed_targets = 0;
  static constexpr unsigned stack = 32;
  struct Signature {
    unsigned char modifier : 6;
    bool key_b : 1;
    bool operator==(const Signature&) const = default;
  };
  std::array<Signature, 32> signatures{};
  static Signature SignatureOf(const Operation& op) {
    return {static_cast<unsigned char>(op.right_stack ? stack : op.right),
            op.pointer_action == PointerAction::kSignCodeB ||
                op.pointer_action == PointerAction::kAuthenticateCodeB};
  }
  void InvalidateSignatures(unsigned reg) {
    for (auto bits = signed_targets; bits; bits &= bits - 1) {
      const auto dst = static_cast<unsigned>(std::countr_zero(bits));
      if (reg == dst || reg == signatures[dst].modifier)
        signed_targets &= ~(std::uint32_t{1} << dst);
    }
  }
  static JoinResult Join(RegisterTargets& dst, const RegisterTargets& src) {
    const auto common = CommonWords(dst.known & src.known & ~(dst.integers ^ src.integers),
                                    dst.address, src.address);
    auto shared = dst.signed_targets & src.signed_targets;
    for (auto bits = shared; bits; bits &= bits - 1) {
      const auto reg = std::countr_zero(bits);
      if (dst.address[reg] != src.address[reg] ||
          dst.signatures[reg] != src.signatures[reg])
        shared &= ~(std::uint32_t{1} << reg);
    }
    const auto flags = static_cast<detail::FlagSet>(dst.flags | src.flags);
    const bool changed = common != dst.known || shared != dst.signed_targets || flags != dst.flags;
    dst.flags = flags;
    dst.signed_targets = shared;
    dst.known = common;
    return {changed, {}};
  }
};

}  // namespace

template <class Graph>
std::optional<Failure> detail::ProveRegisterTargets(FlowStorage<Graph>& flow,
                                                    std::uint64_t start,
                                                    const CodeBase& base,
                                                    artifact::Bytes code,
                                                    const Target& target) {
  const bool fixed = std::holds_alternative<artifact::VirtualAddress>(base);
  const auto& roles = target.roles;
  std::vector<std::size_t> splits;
  std::optional<Failure> decode_error;
  if (!roles.Valid() || roles.size > 32)
    return Failure{0, "invalid_register_roles", Stage::kControl};
  auto transfer = [&](std::size_t i, const Operation& op,
                      RegisterTargets& state) -> std::string_view {
    auto bit = [](unsigned id) {
      return id < 32 ? std::uint32_t{1} << id : 0u;
    };
    auto known = [&](unsigned id) { return (state.known & bit(id)) != 0; };
    auto address_known = [&](unsigned id) { return known(id) && !(state.integers & bit(id)); };
    if (op.register_target) {
      if (op.AuthenticatesTarget()) {
        if (!(state.signed_targets & bit(op.left)) ||
            state.signatures[op.left] != RegisterTargets::SignatureOf(op))
          return "unproven_authenticated_target";
      } else if (!address_known(op.left)) {
        return "unproven_register_target";
      }
      const auto address = state.address[op.left];
      auto& point = flow.graph[i];
      const bool local_symbol = op.op == Op::kBranch && op.symbolic_pc;
      if (point.target_observed &&
          (local_symbol ? start + point.target * 4 : op.value) != address)
        return "unproven_register_target";
      if (address % 4) return "misaligned_target";
      auto& resolved = *point.operation;
      if (!point.target_observed && op.op == Op::kBranch) {
        flow.started_jump_expansion = true;
        if (address >= start && address - start < code.size()) {
          point.target = static_cast<std::size_t>((address - start) / 4);
          decode_error = detail::ExtendFlow(code, target.decode, flow, base,
                                            point.target, &splits);
          if (decode_error) return decode_error->reason;
        } else {
          resolved.op = Op::kTailCall;
          flow.calls.push_back(i);
          flow.has_exit = true;
        }
      }
      // Provisional until every incoming path, including new backedges,
      // has been checked. No call summary is published during discovery.
      if (!fixed && resolved.op == Op::kBranch && resolved.AuthenticatesTarget()) {
        resolved.symbolic_pc = true;
        resolved.value = std::get<FunctionBase>(base).index;
      } else {
        resolved.value = address;
      }
      if (resolved.op != Op::kBranch) point.target = SIZE_MAX;
      point.target_observed = true;
    }
    if (op.op == Op::kCall || op.EnvironmentTransfer()) {
      state.known = state.signed_targets = 0;
      state.flags = UINT16_MAX;
      return {};
    }
    // Observe old operands before either result of a flag-setting operation
    // replaces them. A relative address is not a known integer at run time.
    const auto operand = [&](unsigned reg) -> std::optional<std::uint64_t> {
      if (reg == roles.zero) return 0;
      if (!known(reg)) return {};
      return state.address[reg];
    };
    const auto prior_flags = state.flags;
    if (op.flags) {
      const auto integer = [&](unsigned reg) -> std::optional<std::uint64_t> {
        if (!fixed && address_known(reg)) return {};
        return operand(reg);
      };
      std::optional<std::uint64_t> difference;
      if (!fixed && !op.immediate && address_known(op.left) && address_known(op.right))
        difference = state.address[op.left] - state.address[op.right];
      state.flags = DiscoveryFlags(op, roles, state.flags, integer(op.left),
                                  op.immediate ? std::optional{op.value} : integer(op.right), difference);
    }
    if (LocalPath(op.op) != ir::NormalPath::kFallthrough ||
        op.PreservesRegisterFile())
      return {};
    auto forget = [&](unsigned reg) {
      if (reg == roles.zero) return;
      state.known &= ~bit(reg);
      state.InvalidateSignatures(reg);
    };
    if (op.AdjustsStack() || op.destination_stack ||
        (op.memory.Writeback() && op.memory.stack))
      state.InvalidateSignatures(RegisterTargets::stack);
    if (op.AdjustsStack() || op.destination_stack) return {};
    if (op.Bulk()) {
      op.ProgressRegisters(forget);
      return {};
    }
    if (op.memory.Writeback() && !op.memory.stack) forget(op.left);
    if (op.AtomicBlock()) {
      op.BlockResults(roles.zero, forget);
      return {};
    }
    if (op.ConditionalStore()) forget(op.memory.status);
    if (op.op == Op::kStore || op.op == Op::kGuardedStore || op.TagStore() ||
        !op.GeneralData())
      return {};
    if (op.HasPairedResult()) forget(op.SecondResult());
    if (op.dst == roles.zero || op.dst >= roles.size) return {};
    state.InvalidateSignatures(op.dst);
    // Only single-modifier code signatures on a proven address establish
    // a new target. The runtime must still authenticate before dispatch.
    if (op.op == Op::kPointerTransform && !op.TransformsLink() &&
        op.extra == roles.zero && op.dst == op.left && op.dst != op.right &&
        (op.pointer_action == PointerAction::kSignCodeA ||
         op.pointer_action == PointerAction::kSignCodeB) && address_known(op.dst)) {
      state.signatures[op.dst] = RegisterTargets::SignatureOf(op);
      state.signed_targets |= bit(op.dst);
      state.known &= ~bit(op.dst);
      return {};
    }
    auto& dst = state.address[op.dst];
    bool integer = false;
    if (op.op == Op::kRelativeAddress && op.symbolic_pc && !op.distance) {
      dst = start + i * 4 + static_cast<std::uint64_t>(op.displacement);
    } else if (Selects(op.op) || UsesCarry(op.op)) {
      const auto evaluate = UsesCarry(op.op) ? CarryWord : SelectWord;
      const auto selected = evaluate(op, prior_flags, operand(op.left), operand(op.right),
                                     !fixed && address_known(op.left), !fixed && address_known(op.right));
      if (!selected) {
        state.known &= ~bit(op.dst);
        return {};
      }
      integer = !fixed && !selected->relative;
      dst = selected->value;
    } else {
      const auto rule = ScalarTransfer::Describe(op, roles);
      if (!rule) {
        state.known &= ~bit(op.dst);
        return {};
      }
      std::array<std::uint64_t, ScalarTransfer::max_inputs> operands{};
      unsigned bases = 0, missing = 0;
      for (unsigned n = 0; n < rule->count; ++n) {
        const auto reg = rule->inputs[n];
        if (reg == roles.zero) continue;
        if (!known(reg)) {
          missing |= 1u << n;
          continue;
        }
        operands[n] = state.address[reg];
        if (!fixed && address_known(reg)) bases |= 1u << n;
      }
      // A relative input can participate in a proven translation, or
      // disappear from the result. Its link-time bits are never a constant.
      auto translation = ScalarTransfer::Translation::kUnknown;
      if (bases) {
        translation = !missing && ScalarTransfer::PreservesBase(op, roles)
            ? ScalarTransfer::Translation::kRelative
            : ScalarTransfer::RegisterArithmetic(op, bases, missing, operands);
      }
      if (translation != ScalarTransfer::Translation::kUnknown) {
        integer = translation == ScalarTransfer::Translation::kInteger;
        dst = ScalarTransfer::Evaluate(op, operands[0], operands[1], operands[2]);
      } else {
        const auto exact = ExactScalarValue(op, *rule, operands, missing | bases);
        if (!exact) {
          state.known &= ~bit(op.dst);
          return {};
        }
        integer = !fixed;
        dst = *exact;
      }
    }
    if (integer) state.integers |= bit(op.dst);
    else state.integers &= ~bit(op.dst);
    state.known |= bit(op.dst);
    return {};
  };
  const auto edge = [](const Operation& op, ir::FlowEdgeKind kind, RegisterTargets& state) {
    state.flags = StructuralFlags(op, kind, state.flags);
  };
  auto failure =
      detail::Propagate<true>(flow, RegisterTargets{}, RegisterTargets::Join,
                              transfer, Stage::kControl, &splits, edge);
  if (decode_error) return decode_error;
  if (failure) return failure;
  if (!flow.has_exit) return Failure{0, "no_proven_return", Stage::kControl};
  return {};
}
template std::optional<Failure> detail::ProveRegisterTargets(
    FlowStorage<detail::DiscoveryGraph>&, std::uint64_t, const CodeBase&,
    artifact::Bytes, const Target&);

static bool SupportsSupervisorResumption(const Flow& flow, detail::CheckedReturns* checked = nullptr);

namespace {
// Resume only after the current transfer's completion contract is known.
// A point is queued once even if several incoming edges meet there.
template<class Work>
struct NormalWalk {
  std::vector<bool> reached;
  Work work;

  void Mark(const Flow& flow, std::size_t site) {
    if (site >= reached.size() || reached[site] || !flow.graph[site].operation) return;
    reached[site] = true;
    work.push_back(site);
  }
  void Expand(const Flow& flow) {
    const auto site = work.back();
    work.pop_back();
    flow.graph[site].VisitNormalSuccessors(site, [&](unsigned, ir::FlowEdgeKind, std::size_t next) {
      Mark(flow, next);
    });
  }
};

// Created only when a closed ordinary call precedes further dependencies.
// Keep the original call list intact until the projected solve commits.
struct CallFrontier {
  NormalWalk<std::vector<std::size_t>> walk;
  std::vector<bool> pending;
  std::vector<std::size_t> sites;

  CallFrontier(const Flow& flow, std::size_t cursor)
      : walk{std::vector<bool>(flow.graph.size()), {}}, pending(flow.graph.size()) {
    sites.reserve(flow.calls.size());
    for (std::size_t i = 0; i < flow.calls.size(); ++i) {
      if (i < cursor) sites.push_back(flow.calls[i]);
      else pending[flow.calls[i]] = true;
    }
    walk.Mark(flow, 0);
  }
  bool Advance(const Flow& flow) {
    while (!walk.work.empty()) {
      const auto site = walk.work.back();
      if (pending[site]) {
        pending[site] = false;
        sites.push_back(site);
        return true;  // Expand this site on resumption, never speculatively.
      }
      walk.Expand(flow);
    }
    return false;
  }
};

// Only recursive components need a second reachability question. A call
// can reach its continuation once its target has some finite return path.
// This is a structural witness, not a termination claim for all inputs.
struct CallFrame {
  std::size_t id;
  Flow flow{};
  std::size_t cursor = 0;
  std::size_t parent = 0, low = 0;
  // Only tail transfers can add a non-local normal exit. Each starts
  // as possible until the callee supplies a closed contrary proof.
  std::size_t returning_tails = 0;
  bool self_edge = false;
  bool forwards_abrupt = false;
  bool terminal_calls = false;
  // The last word's sequential edge must be discharged before ABI solving.
  bool pending_resume = false;
  Failure MissingResume() const {
    return {(flow.graph.size() - 1) * 4, "fallthrough_outside", Stage::kControl};
  }
  // Original binding diagnostic, independent of the projected call order.
  std::size_t first_unbound = SIZE_MAX;
  // Preserve the original SSA refusal until a closed call actually
  // changes reachability. Another arm's binding failure cannot erase it.
  std::size_t deferred_register = SIZE_MAX;
  std::unique_ptr<CallFrontier> frontier{};
  bool AdvanceCall() {
    if (!frontier) {
      if (cursor == flow.calls.size()) return false;
      if (!terminal_calls) {
        ++cursor;
        return true;
      }
      frontier = std::make_unique<CallFrontier>(flow, cursor);
    }
    return frontier->Advance(flow);
  }
  std::span<const std::size_t> Visited() const {
    if (frontier) return frontier->sites;
    return std::span(flow.calls).first(cursor);
  }
  void RestoreContinuations() {
    if (!terminal_calls) return;
    for (const auto site : flow.calls) flow.graph[site].ordinary_call_no_return = false;
    terminal_calls = false;
  }
  std::size_t writer_tails = 0;
  // Count these separately: they cannot close a plain write footprint.
  std::size_t opaque_writer_tails = 0;
  bool forwards_single_store = false;
  bool forwards_supervisor = false;
  detail::CallEffects effects{};

  // A sequential supervisor response may replace the entire state.
  // A restored direct tail can delegate that state, but only a separate
  // guard can authorize a caller's ordinary continuation.
  bool CheckableEnvironmentReturn(const artifact::Function& fn) const {
    if (!effects.local_abi_verified || flow.has_register_targets || fn.exceptions ||
        fn.fragmented_instructions || fn.preemptible) return false;
    if (!forwards_supervisor) {
      if (!flow.boundaries.environment_transfer || !flow.boundaries.return_site) return false;
      // Closed helpers can prepare the request. The guard wraps the entire
      // body, so no helper may run on an unchecked environment reply.
      if (!flow.calls.empty() && !SupportsSupervisorResumption(flow)) return false;
    }
    return std::ranges::all_of(flow.graph, [&](const auto& point) {
      if (!point.operation) return true;
      const auto& op = *point.operation;
      if (op.EnvironmentTransfer()) return op.op == Op::kSupervisorCall;
      if (op.op == Op::kTailCall) return forwards_supervisor && op.PlainDirectCall();
      return !op.TransformsLink() && !op.UnknownStorageEffect() &&
             (LocalPath(op.op) != ir::NormalPath::kTerminal || op.PlainReturn());
    });
  }
};

// The ABI walk has already checked every exit. Only publish a plain
// external writer. Each call must forward such a writer at a restored
// tail or independently prove that all its writes are private.
// An address layout alone says nothing about ordering or extra effects.
bool PlainTailWriter(const CallFrame& frame) {
  if (frame.effects.table || frame.flow.derives_stack || !frame.effects.local_stack_writes ||
      frame.writer_tails + frame.effects.private_calls != frame.flow.calls.size())
    return false;
  // A single-transfer signature describes the leaf's own operand.
  // Require a complete projection before combining it with other paths.
  const auto bases = frame.effects.parameter_writes.inputs;
  if (frame.forwards_single_store && (!bases || bases == UINT32_MAX)) return false;
  bool writes = false;
  for (const auto& point : frame.flow.graph) {
    if (!point.operation) continue;
    const auto& op = *point.operation;
    if (op.AccessesMemory()) {
      // Reads still execute and can fault, but do not enlarge the write set.
      // Integer and fixed-width vector operands share the address contract.
      // ParameterWrites projects the full TransferSequence when bounded;
      // the callee still owns the register bank, ordered accesses and faults.
      // A scaled store additionally needs complete parameter provenance.
      const bool structure = op.PlainStructureTransfer();
      if (!structure && !op.PlainIntegerTransfer() && !op.PlainVectorDataTransfer()) {
        if (!op.RuntimeAccessEnvelope()) return false;
        const auto inputs = frame.effects.parameter_writes.inputs;
        if (op.WritesMemory() && (!inputs || inputs == UINT32_MAX)) return false;
      }
      // The ABI has checked SP transitions and restoration. The local
      // range check above excludes writes into the incoming frame.
      if (!structure && op.memory.Writeback() && !op.memory.stack && !detail::PlainWriterUpdate(op))
        return false;
      writes |= op.WritesMemory() && !op.memory.stack;
    } else if (op.AdjustsStack()) {
      if (op.op != Op::kAdjustStack || op.StackRegisterOffset()) return false;
    } else if (op.UnknownStorageEffect() ||
               (op.SystemAccess() && !NativePhase{op, false}.Describe().reads_execution_state) ||
               op.TransformsLink() || op.register_target ||
               (op.PreservesRegisterFile() && op.op != Op::kNop)) {
      // Only a modeled execution-state read may pass the system gate.
      // The callee still performs the read and can trap before writeback.
      return false;
    }
  }
  return writes || frame.writer_tails != 0;
}

using ActiveCalls = std::unordered_map<std::size_t, std::size_t>;

bool HasReturnPaths(const CallFrame& root, std::span<const CallFrame> frames,
                    const ActiveCalls& active, std::size_t first) {
  struct Position {
    std::size_t member, instruction;
  };
  struct Reachability {
    std::vector<unsigned char> seen;
    std::vector<Position> waiting;
    bool returns = false;
  };
  const auto count = frames.size() + 1 - first;
  std::vector<Reachability> state(count);
  std::vector<Position> work;
  for (std::size_t i = 0; i < count; ++i) work.push_back({i, 0});
  std::size_t remaining = count;
  while (!work.empty()) {
    auto [member, i] = work.back();
    work.pop_back();
    auto& local = state[member];
    if (local.returns) continue;
    const auto slot = first + member;
    const auto& graph = (slot ? frames[slot - 1] : root).flow.graph;
    if (local.seen.empty()) local.seen.resize(graph.size());
    // graph.size() is the continuation of a returning tail call.
    while (i < graph.size()) {
      if (local.seen[i]) break;
      local.seen[i] = 1;
      const auto& point = graph[i];
      const auto op = point.operation->op;
      if (op == Op::kReturn) {
        i = graph.size();
        break;
      }
      if (op == Op::kCall || op == Op::kTailCall) {
        const auto next = op == Op::kCall ? i + 1 : graph.size();
        const auto target = active.find(point.target);
        if (target != active.end()) {
          // An edge to an earlier active component would have lowered
          // this component's root. External callees are already proven.
          if (target->second < first) return false;
          auto& callee = state[target->second - first];
          if (!callee.returns) {
            callee.waiting.push_back({member, next});
            break;
          }
        }
        i = next;
      } else if (LocalPath(op) == ir::NormalPath::kTerminal) {
        break;
      } else if (op == Op::kBranch) {
        i = point.target;
      } else {
        if (Branch(op)) work.push_back({member, point.target});
        ++i;
      }
    }
    if (i == graph.size()) {
      local.returns = true;
      if (!--remaining) return true;
      work.insert(work.end(), local.waiting.begin(), local.waiting.end());
    }
  }
  return false;
}
}  // namespace

const CallIndex::AddressEntry* CallIndex::FindAddress(Location key) const {
  auto pos = std::lower_bound(addresses_.begin(), addresses_.end(), key,
                              [](const auto& item, const auto& value) {
                                return item.location < value;
                              });
  if (pos == addresses_.end() || pos->location != key || pos->ambiguous)
    return nullptr;
  return &*pos;
}

// Only a known unconditional address may identify an entry or linker stub.
// Keep declaration evidence separate from the physical transfer operand.
void CallIndex::DescribeFirstHop(artifact::ReadingCall& call) const {
  if (call.requires_preservation || (!call.section_target && !call.address)) return;
  const auto key = call.section_target
      ? Location{call.section_target->section, call.section_target->offset}
      : Location{0, call.address->value};
  if (const auto* entry = FindAddress(key)) {
    const auto& target = functions_[entry->index];
    call.preemptible = target.preemptible;
    call.symbol = target.name;
    if (!target.preemptible) call.function = entry->index;
  } else if (call.address && procedures_) {
    const auto procedure = procedures_(*call.address);
    if (const auto* imported = std::get_if<const artifact::ImportWrite*>(&procedure))
      call.imported = *imported;
    else if (const auto* definition = std::get_if<const artifact::ProcedureDefinition*>(&procedure))
      call.procedure_definition = *definition;
    else
      call.procedure_resolver = std::get<const artifact::ProcedureResolver*>(procedure);
  }
}

std::optional<artifact::CodeLocation> CallIndex::LocateCode(artifact::VirtualAddress address) const {
  if (model_ == AddressModel::kSections || address.value % 4) return {};
  const auto next = std::ranges::upper_bound(addresses_, Location{0, address.value},
                                             {}, &AddressEntry::location);
  if (next == addresses_.begin()) return {};
  const auto& entry = *std::prev(next);
  if (entry.ambiguous || entry.location.first || !entry.valid_data_ranges) return {};
  const auto& fn = functions_[entry.index];
  const auto offset = address.value - entry.location.second;
  // A symbol root was decoded even when the range spans unvisited gaps.
  // Do not infer any interior location from the enclosing byte span.
  if (!fn.refusal.empty() ||
      (fn.fragmented_instructions && (offset || !artifact::IsDeclaredRange(fn.evidence))) ||
      offset % 4 ||
      offset >= fn.code.size() || fn.code.size() - offset < 4) return {};
  const auto next_data = std::ranges::upper_bound(fn.embedded_data, offset, {}, &artifact::DataRange::end);
  if (next_data != fn.embedded_data.end() && next_data->begin < offset + 4) return {};
  return artifact::CodeLocation{entry.index, offset};
}

bool CallIndex::OwnsEntry(std::size_t index, Location key) const {
  // Most images enumerate functions in address order. A sparse or
  // reordered address domain must use the same lookup as direct calls.
  if (index < addresses_.size() && addresses_[index].index == index) {
    const auto& entry = addresses_[index];
    return entry.location == key && !entry.ambiguous;
  }
  const auto* entry = FindAddress(key);
  return entry && entry->index == index;
}
static std::pair<std::uint32_t, std::uint64_t> AddressCoordinates(const artifact::Address& address) {
  if (const auto* section = std::get_if<artifact::SectionOffset>(&address))
    return {section->section, section->offset};
  return {0, std::get<artifact::VirtualAddress>(address).value};
}

static Failure UnboundTransfer(const Point& point, std::size_t site, std::uint64_t start) {
  const auto at = point.Word(site) * 4;
  const auto& op = *point.operation;
  // Reconstruct the reason only for a demanded edge. Relocations use the
  // fixup's section and offset, never the instruction's raw displacement.
  if (point.target == SIZE_MAX && !op.register_target && !op.relocated_call &&
      !detail::RelativeTarget(start + at, op.displacement))
    return Failure{at, "call_address_overflow", Stage::kControl};
  return Failure{at,
                 point.target != SIZE_MAX ? "preemptible_call_target"
                 : point.operation->op == Op::kTailCall ? "external_target"
                                                       : "unresolved_call_target",
                 Stage::kControl};
}

std::optional<Failure> CallIndex::Resolve(std::size_t index, Flow& flow,
                                         bool guard_register_calls,
                                         std::size_t* first_unbound) const {
  const auto& fixups = functions_[index].calls;
  for (const auto& fixup : fixups) {
    const auto site = fixup.offset / 4;
    if (fixup.offset % 4 || site >= flow.graph.size() ||
        !flow.graph[site].operation ||
        flow.graph[site].operation->op !=
            (fixup.tail ? Op::kTailCall : Op::kCall))
      return Failure{static_cast<std::size_t>(fixup.offset),
                     "invalid_call_fixup", Stage::kControl};
  }
  if (flow.calls.empty()) return {};
  const auto& address = functions_[index].start;
  const bool section = std::holds_alternative<artifact::SectionOffset>(address);
  const auto [domain, start] = AddressCoordinates(address);
  if (!OwnsEntry(index, {domain, start}))
    return Failure{flow.graph[flow.calls.front()].Word(flow.calls.front()) * 4,
                   "unverified_call_address", Stage::kControl};
  bool prior_call = false;
  for (auto i : flow.calls) {
    auto& point = flow.graph[i];
    auto& op = *point.operation;
    const auto at = point.Word(i) * 4;
    const auto pc = start + at;  // Entire function checked by the index.
    if (guard_register_calls && op.register_target) {
      // A jump forwards the incoming link. Only an ordinary call writes it.
      op.value = op.op == Op::kCall ? pc + 4 : 0;
      continue;
    }
    const auto fixup = std::lower_bound(
        fixups.begin(), fixups.end(), at,
        [](const auto& item, auto offset) { return item.offset < offset; });
    const AddressEntry* callee = nullptr;
    if (op.register_target) {
      if (first_unbound && !point.target_observed) {
        if (*first_unbound == SIZE_MAX) *first_unbound = i;
        continue;
      }
      callee = FindAddress({domain, op.value});
    } else if (fixup != fixups.end() && fixup->offset == at) {
      if (!section) return Failure{at, "invalid_call_fixup", Stage::kControl};
      callee = FindAddress({fixup->target.section, fixup->target.offset});
      op.relocated_call = true;
    } else if (const auto destination = detail::RelativeTarget(pc, op.displacement)) {
      callee = FindAddress({domain, *destination});
    }
    point.target = callee && functions_[callee->index].refusal.empty()
                       ? callee->index : SIZE_MAX;
    if (RequiresBinding(point.target)) {
      // Only a prior ordinary call can remove this dependency. Still
      // validate every fixup and relative address, including later sites.
      if (!first_unbound || !prior_call) return UnboundTransfer(point, i, start);
      if (*first_unbound == SIZE_MAX) *first_unbound = i;
      continue;
    }
    prior_call |= op.op == Op::kCall;
    op.symbolic_pc = section || model_ == AddressModel::kRebased;
    if (op.AuthenticatesTarget() && !op.symbolic_pc)
      op.displacement = std::bit_cast<std::int64_t>(op.value - (pc + 4));
    op.value = op.symbolic_pc ? index : pc + 4;
  }
  return {};
}

void CallIndex::PlanCleanups(std::size_t index, const Flow& flow,
                             detail::CallEffects& effects) const {
  const auto& fn = functions_[index];
  const auto* start = std::get_if<artifact::VirtualAddress>(&fn.start);
  if (!start || model_ == AddressModel::kSections || !effects.table->verified ||
      fn.fragmented_instructions || !fn.embedded_data.empty() ||
      !fn.calls.empty())
    return;
  const auto& table = *effects.table;
  auto resume = [&](std::uint64_t pc) {
    const auto* it = FindAddress({0, pc});
    if (!it) return false;
    const auto& callee = functions_[it->index];
    return callee.resume_candidate && !callee.preemptible &&
           callee.refusal.empty() && !callee.code.empty();
  };
  std::vector<detail::LandingSite> sites;
  ir::ExceptionRouteCursor<artifact::ExceptionRoute> routes(table.routes);
  ir::ExceptionRouteCursor<artifact::FrameRow> rows(table.frames);
  for (const auto site : flow.calls) {
    const auto& point = flow.graph[site];
    if (point.operation->op != Op::kCall ||
        summaries_[point.target].load(std::memory_order_relaxed).Status() !=
            Summary::kPrivate)
      continue;
    const auto* route = routes.Find(site * 4);
    if (!route || !route->target || table.RequiresMatching(*route) ||
        route->target >= fn.code.size() || !rows.Find(site * 4))
      continue;
    sites.push_back({static_cast<std::size_t>(route->target), site});
  }
  if (sites.empty()) return;
  std::sort(sites.begin(), sites.end(),
            [](auto a, auto b) { return a.offset < b.offset; });
  auto plan = std::make_unique<CleanupPlan>();
  std::optional<FunctionBase> rebased;
  if (model_ == AddressModel::kRebased) rebased = FunctionBase{index};
  if (!detail::BuildCleanupRegions(fn.code, start->value, rebased, target_.decode, flow,
                                   table.frames, sites, *plan, resume))
    return;
  effects.cleanup = std::move(plan);
}

artifact::Bytes CallIndex::EntryBytes(std::size_t index) const {
  if (index >= functions_.size() || model_ == AddressModel::kSections) return {};
  const auto& fn = functions_[index];
  const auto* address = std::get_if<artifact::VirtualAddress>(&fn.start);
  if (!address || fn.fragmented_instructions || !fn.calls.empty()) return {};
  auto code = fn.code;
  if (!fn.refusal.empty()) {
    const auto window = std::ranges::lower_bound(entry_windows_, index, {}, &artifact::EntryWindow::function);
    if (window == entry_windows_.end() || window->function != index ||
        !code.empty() || fn.exceptions || !fn.embedded_data.empty()) return {};
    code = window->bytes;
  }
  if (code.empty() || code.size() > UINT64_MAX - address->value) return {};

  return code;
}

void CallIndex::ReadWindow(std::size_t index, artifact::RecoveryEvidence& evidence) const {
  const auto code = EntryBytes(index);
  if (code.empty()) return;
  const auto& fn = functions_[index];
  const auto address = std::get<artifact::VirtualAddress>(fn.start);
  const bool relative = model_ == AddressModel::kRebased;
  using Window = artifact::RecoveryEvidence::WindowReading;
  // A bare branch is an observable transfer, not an empty executable
  // prefix. Do not resolve through the destination or infer a tail call.
  const auto first = DecodeWord(code, 0, target_.decode);
  const auto* op = std::get_if<Operation>(&first);
  if (!op) return;
  if (op->op == Op::kBranch && !op->register_target) {
    const auto target = detail::RelativeTarget(address.value, op->displacement);
    if (!target || *target % 4 || (*target >= address.value && *target - address.value < code.size()))
      return;
    const auto* entry = FindAddress({0, *target});
    if (!entry || !functions_[entry->index].refusal.empty() || functions_[entry->index].code.empty())
      return;
    evidence.reading_window = Window{4, relative, artifact::VirtualAddress{*target}};
    return;
  }
  // Supply the original PC for address materialization. An outside branch
  // becomes a tail in this model, so reject every call including tails.
  if (fn.evidence != artifact::Evidence::kFrameRange) return;
  const CodeBase base = relative ? CodeBase{FunctionBase{index}} : CodeBase{address};
  Flow flow;
  if (DecodeFlow(code, target_.decode, flow, base) || !flow.calls.empty() ||
      flow.has_register_targets) return;
  bool body = false, returns = false;
  for (const auto& point : flow.graph) {
    if (!point.operation) continue;
    const auto& instruction = *point.operation;
    if (instruction.PlainReturn()) returns = true;
    else if (instruction.op == Op::kReturn) return;
    else if (instruction.op != Op::kNop && !Branch(instruction.op)) body = true;
  }
  if (!returns || !body) return;
  evidence.reading_window = Window{code.size(), relative, {}, flow.boundaries.environment_transfer};
  ReadControl(index, flow, evidence);
  if (evidence.reading.empty()) evidence.reading_window.reset();
}

static artifact::TargetLoadOperand TargetOperand(const Point&, std::size_t, const RegisterRoles&,
                                                 artifact::LoadPart = artifact::LoadPart::kSingle);

// On normal completion these operations can change at most one GPR
// and NZCV. A vector destination never aliases a general register.
// This describes clobbers only, not the value or purity of the result.
static bool LocalRegisterEffect(const Operation& op) {
  if (op.AccessesMemory() || op.memory.Writeback() || op.UnknownStorageEffect() ||
      op.TransformsLink() || op.AdjustsStack() || op.HasPairedResult()) return false;
  const auto vector = [](RegisterView view) {
    return view == RegisterView::kVectorLow || view == RegisterView::kVectorHigh ||
           view == RegisterView::kVectorFull;
  };
  return detail::Selects(op.op) || detail::UsesCarry(op.op) || detail::ConditionalCompare(op.op) ||
         detail::UpdatesFlags(op.op) || op.op == Op::kReadFlags || op.op == Op::kWriteFlags ||
         vector(op.data_view) || vector(op.left_view);
}

// A landing can receive arbitrary live state, including from a redispatch.
// A load in a loop denotes its last execution, never an immutable read.
static std::vector<LocalArgument> JumpProducers(std::span<const Point> points,
                                               std::span<const std::size_t> entries,
                                               const RegisterRoles& roles,
                                               artifact::JumpRegion& region,
                                               ReadingOrigins::PreparedValues& prepared,
                                               std::vector<std::uint64_t>& joined) {
  auto& calls = region.requests;
  using Writers = std::array<std::uint32_t, 32>;
  if (calls.empty() || points.size() > UINT32_MAX || roles.size > Writers{}.size())
    return {};
  // Equal architectural words can survive a merge that has no common
  // writer. Keep the value independent of writer and address identity.
  struct Constants {
    RegisterWords words{};
    std::uint32_t known = 0;
    detail::FlagSet flags = UINT16_MAX;
    void Set(unsigned reg, std::optional<std::uint64_t> value) {
      const auto bit = std::uint32_t{1} << reg;
      if (value) {
        words[reg] = *value;
        known |= bit;
      } else known &= ~bit;
    }
    bool Has(unsigned reg) const { return known & (std::uint32_t{1} << reg); }
  };
  struct State {
    Writers before{};
    Constants constants{};
    bool reached = false, queued = false;
    bool address_visited = false;
    std::array<bool, 2> base_load{};
  };
  PhaseArena scratch;
  std::pmr::vector<State> states(points.size(), &scratch);
  // Two paths can copy one pointer at different sites. Keep their common
  // source independently of the last physical writer, only for indirect calls.
  // A response without a unique writer still identifies the latest
  // host-supplied state. A landing also starts a fresh state.
  enum class Sample : std::uint8_t { kLocal, kLanding, kResponse, kEither };
  struct Origin {
    std::uint32_t writer;
    std::uint8_t reg;
    Sample sample = Sample::kLocal;
    bool operator==(const Origin&) const = default;
  };
  using Origins = std::array<std::optional<Origin>, 32>;
  std::pmr::vector<Origins> sources(&scratch);
  if (std::ranges::any_of(calls, [](const auto& call) { return call.target_register.has_value(); }))
    sources.resize(points.size());
  struct Contribution {
    Writers writes{};
    Origins sources{};
    Constants constants{};
    std::optional<std::uint64_t> result{};
  };
  const auto live_state = [&](std::uint32_t writer) {
    Contribution state;
    if (!sources.empty())
      for (unsigned reg = 0; reg < roles.size; ++reg)
        if (reg != roles.zero)
          state.sources[reg] = Origin{writer, static_cast<std::uint8_t>(reg),
                                      writer ? Sample::kResponse : Sample::kLanding};
    return state;
  };
  std::pmr::vector<std::size_t> pending(&scratch);
  // First contribution initializes the row. A conflicting edge can only
  // withdraw a writer (zero), so cyclic paths converge without retries
  // for identical contributions. Publish only after the queue drains.
  const auto common_sample = [](Origin a, const std::optional<Origin>& b) -> std::optional<Origin> {
    if (!b || a.reg != b->reg || a.sample == Sample::kLocal || b->sample == Sample::kLocal)
      return {};
    return Origin{0, a.reg, a.sample == b->sample ? a.sample : Sample::kEither};
  };
  const auto intersect = [&](auto& row, const auto& incoming, auto weaken) {
    bool changed = false;
    for (unsigned reg = 0; reg < roles.size; ++reg) {
      auto& prior = row[reg];
      if (prior && prior != incoming[reg]) {
        const auto next = weaken(prior, incoming[reg]);
        if (prior == next) continue;
        prior = next;
        changed = true;
      }
    }
    return changed;
  };
  const auto merge = [&](std::size_t site, const Contribution& incoming) {
    auto& state = states[site];
    if (!state.reached) {
      state.constants = incoming.constants;
      state.reached = true;
      state.before = incoming.writes;
      if (!sources.empty()) sources[site] = incoming.sources;
      return true;
    }
    bool changed = intersect(state.before, incoming.writes, [](auto, auto) { return 0u; });
    auto& prior = state.constants;
    const auto common = CommonWords(prior.known & incoming.constants.known,
                                    prior.words, incoming.constants.words);
    changed |= prior.known != common;
    prior.known = common;
    const auto flags = prior.flags | incoming.constants.flags;
    changed |= prior.flags != flags;
    prior.flags = flags;
    if (!sources.empty())
      changed |= intersect(sources[site], incoming.sources,
                           [&](const auto& a, const auto& b) { return common_sample(*a, b); });
    return changed;
  };
  const auto transfer = [&](std::size_t site, Contribution after) {
    const auto& point = points[site];
    const auto& op = *point.operation;
    const auto writer = static_cast<std::uint32_t>(site + 1);
    const auto operand = [&](unsigned reg) -> std::optional<std::uint64_t> {
      if (reg == roles.zero) return 0;
      if (reg >= roles.size || !after.constants.Has(reg)) return {};
      return after.constants.words[reg];
    };
    const auto prior_flags = after.constants.flags;
    if (op.flags)
      after.constants.flags = DiscoveryFlags(op, roles, after.constants.flags,
          op.left_stack ? std::nullopt : operand(op.left),
          op.immediate ? std::optional{op.value} : op.right_stack ? std::nullopt : operand(op.right), {});
    if (op.op == Op::kCall) {
      after = live_state(writer);
    } else if (op.PlainIntegerTransfer() || op.PlainVectorDataTransfer()) {
      detail::VisitTransferWrites(op, [&](unsigned reg, detail::TransferWrite kind) {
        if (reg >= roles.size || reg == roles.zero) return;
        after.writes[reg] = kind == detail::TransferWrite::kLoad ? writer : 0;
        after.constants.Set(reg, {});
        // Writeback supplies an address calculation on success. It is
        // neither a loaded result nor a prepared argument definition.
        if (after.writes[reg] || detail::PlainWriterUpdate(op))
          after.sources[reg] = Origin{writer, static_cast<std::uint8_t>(reg)};
        else after.sources[reg].reset();
      });
    } else if (!Branch(op.op) && !op.PreservesRegisterFile() && !op.AdjustsStack()) {
      const auto rule = detail::ScalarTransfer::Describe(op, roles);
      const bool reads_flags = FlagDependentScalarWriter(op, roles);
      if (reads_flags) {
        const auto evaluate = detail::UsesCarry(op.op) ? detail::CarryWord : SelectWord;
        if (auto selected = evaluate(op, prior_flags, operand(op.left), operand(op.right), false, false))
          after.result = selected->value;
      }
      if (op.DerivesFrameAddress() || op.op == Op::kRelativeAddress || rule || reads_flags) {
        if (op.dst < roles.size && op.dst != roles.zero && !op.NoDataResult()) {
          if (rule && !op.destination_stack) {
            std::array<std::uint64_t, detail::ScalarTransfer::max_inputs> values{};
            unsigned missing = 0;
            for (unsigned i = 0; i < rule->count; ++i) {
              if (const auto value = operand(rule->inputs[i])) values[i] = *value;
              else missing |= 1u << i;
            }
            after.result = detail::ExactScalarValue(op, *rule, values, missing);
          }
          after.constants.Set(op.dst, after.result);
          after.writes[op.dst] = writer;
          const bool copy = op.bits == 64 && op.RegisterMove(roles.zero) && op.right < roles.size;
          after.sources[op.dst] = copy ? after.sources[op.right]
                                       : Origin{writer, static_cast<std::uint8_t>(op.dst)};
        }
      } else if (LocalRegisterEffect(op)) {
        if (op.GeneralData() && op.dst < roles.size && op.dst != roles.zero) {
          after.writes[op.dst] = 0;
          after.constants.Set(op.dst, {});
          after.sources[op.dst].reset();
        }
      } else {
        // An opaque effect supplies no register identity.
        after = {};
      }
    }
    return after;
  };
  const auto successors = [&](std::size_t site, auto visit) {
    const auto& point = points[site];
    // BR has no static successor. Its allowed destinations are roots.
    if (point.operation->op == Op::kBranch && point.operation->register_target) return;
    point.VisitNormalSuccessors(site, visit);
  };
  std::pmr::vector<std::optional<std::uint64_t>> integers(points.size(), &scratch);
  graph::PropagateValues(pending, merge, [&](auto, const auto& offer) {
    const auto landing = live_state(0);
    for (auto offset : entries) offer(offset / 4, landing);
  }, [&](std::size_t site, const auto& offer) {
    Contribution before{states[site].before};
    before.constants = states[site].constants;
    if (!sources.empty()) before.sources = sources[site];
    auto after = transfer(site, before);
    integers[site] = after.result;
    const auto flags = after.constants.flags;
    successors(site, [&](unsigned, ir::FlowEdgeKind edge, std::size_t next) {
      after.constants.flags = StructuralFlags(*points[site].operation, edge, flags);
      offer(next, after);
    });
  }, [&](std::size_t site) -> bool& { return states[site].queued; });
  using Source = artifact::ReadingCall::BaseSource;
  const auto direct = [&](std::uint32_t site) -> std::optional<Source> {
    const auto offset = points[site].Word(site) * 4;
    if (integers[site]) return Source{offset, Source::Kind::kConstant, 0, 0, *integers[site]};
    return detail::DirectBaseSource(*points[site].operation, offset);
  };
  const auto state_source = [&](Origin origin) -> std::optional<Source> {
    if (origin.sample == Sample::kLocal) return {};
    if (origin.sample == Sample::kLanding) return Source{0, Source::Kind::kLanding, origin.reg};
    if (origin.sample == Sample::kEither) return Source{0, Source::Kind::kLandingOrResponse, origin.reg};
    if (!origin.writer) return Source{0, Source::Kind::kLatestResponse, origin.reg};
    const auto site = origin.writer - 1;
    return Source{points[site].Word(site) * 4, Source::Kind::kNormalResponse, origin.reg};
  };
  // Resolve only after the region has converged. Copies may have a
  // shared source even across distinct writers. A landing or a response
  // ends the walk, and never supplies an ordinary entry value.
  struct Address {
    Origin origin;
    std::uint64_t addend = 0;
    std::optional<artifact::EvaluatedIndex> index{};
  };
  std::pmr::map<std::uint32_t, Address> adjusted(&scratch);
  std::pmr::vector<std::uint32_t> steps(&scratch);
  const auto resolve_address = [&](Origin origin) -> std::optional<Address> {
    steps.clear();
    Address address{origin};
    while (address.origin.sample == Sample::kLocal) {
      const auto site = address.origin.writer - 1;
      const auto& op = *points[site].operation;
      const bool copy = detail::ScalarTransfer::Copy(op, roles);
      if (integers[site] || (!copy && !detail::ImmediateAddressStep(op) && !detail::LocalIndex(op, roles))) break;
      // Only single-result steps use a site key. Terminal loads retain
      // their original destination, including the selected pair element.
      if (states[site].address_visited) {
        const auto found = adjusted.find(site);
        if (found == adjusted.end()) return {};
        address = found->second;
        break;
      }
      states[site].address_visited = true;
      const auto reg = copy ? op.right : op.left;
      if (reg >= roles.size || reg == roles.zero) return {};
      steps.push_back(site);
      if (!sources.empty()) {
        if (!sources[site][reg]) return {};
        address.origin = *sources[site][reg];
      } else {
        const auto writer = states[site].before[reg];
        if (!writer) return {};
        address.origin = Origin{writer, static_cast<std::uint8_t>(reg)};
      }
    }
    for (auto step : std::views::reverse(steps)) {
      const auto& op = *points[step].operation;
      if (auto index = detail::LocalIndex(op, roles)) {
        // The index is a historical read. Even the same register at a
        // second site cannot be represented by the same observation.
        if (address.index) return {};
        address.index = artifact::EvaluatedIndex{*index, points[step].Word(step) * 4};
      } else if (detail::ImmediateAddressStep(op)) {
        address.addend = detail::ScalarTransfer::Evaluate(op, address.addend, 0);
      }
      adjusted.emplace(step, address);
    }
    return address;
  };
  // Interpret one resolved address identically for a common base and
  // for a single incoming edge. Only common loads enter the demand queue.
  const auto describe_address = [&](Origin origin, const Address& address) -> std::optional<Source> {
    if (auto state = state_source(address.origin)) {
      state->value = address.addend;
      state->computed_index = address.index;
      return state;
    }
    const auto prior = address.origin.writer - 1;
    const auto& op = *points[prior].operation;
    const auto offset = points[prior].Word(prior) * 4;
    if (address.origin.reg == op.left && detail::PlainWriterUpdate(op))
      return Source{offset, Source::Kind::kRegisterAtCalculation, address.origin.reg, 0,
                    static_cast<std::uint64_t>(op.displacement) + address.addend,
                    artifact::LoadPart::kSingle, address.index};
    if (auto source = direct(prior)) {
      source->computed_index = address.index;
      source->value += address.addend;
      if (source->kind == Source::Kind::kConstant && address.addend) {
        const auto calculation = origin.writer - 1;
        source->offset = points[calculation].Word(calculation) * 4;
      }
      return source;
    }
    return {};
  };
  struct Demand { std::size_t site; artifact::LoadPart part; };
  std::pmr::vector<Demand> demand(&scratch);
  // Sample the base at the load, even when the load itself overwrites it.
  // Each demanded intermediate read enters the worklist at most once.
  const auto base_source = [&](std::size_t site) -> std::optional<Source> {
    const auto& load = *points[site].operation;
    if (load.memory.stack) return {};
    const auto origin = sources[site][load.left];
    if (!origin) return {};
    const auto address = resolve_address(*origin);
    if (!address || (address->origin.sample == Sample::kLocal && address->origin.writer == site + 1)) return {};
    if (auto source = describe_address(*origin, *address)) return source;
    const auto prior = address->origin.writer - 1;
    const auto offset = points[prior].Word(prior) * 4;
    const auto part = detail::PointerResult(*points[prior].operation, address->origin.reg, roles);
    if (!part) return {};
    auto& queued = states[prior].base_load[*part == artifact::LoadPart::kSecond];
    if (!queued) {
      queued = true;
      demand.push_back({prior, *part});
    }
    return Source{offset, Source::Kind::kLoad, 0, 0, address->addend, *part, address->index};
  };
  // A redispatch starts a fresh landing state. Within one walk, a
  // backedge through the stack sample can give it several distinct SPs.
  // Borrow precisely the normal edges used by writer propagation above.
  std::pmr::vector<bool> cyclic(&scratch);
  const auto single = [&](std::uint32_t site) {
    if (cyclic.empty()) {
      struct RegionEdges {
        std::span<const State> states;
        const decltype(successors)& visit;
        auto Size() const { return states.size(); }
        bool Includes(std::uint32_t id) const { return states[id].reached; }
        std::uint32_t First(std::uint32_t id) const { return Target(id, 0) == UINT32_MAX ? UINT32_MAX : 0; }
        std::uint32_t Next(std::uint32_t id, std::uint32_t edge) const {
          return Target(id, edge + 1) == UINT32_MAX ? UINT32_MAX : edge + 1;
        }
        std::uint32_t Target(std::uint32_t id, std::uint32_t edge) const {
          std::uint32_t target = UINT32_MAX;
          visit(id, [&](unsigned ordinal, ir::FlowEdgeKind, std::size_t next) {
            if (ordinal == edge) target = static_cast<std::uint32_t>(next);
          });
          return target;
        }
      };
      cyclic.resize(points.size());
      graph::VisitDenseComponents(RegionEdges{states, successors}, scratch, [&](auto members, bool cycle) {
        if (cycle) for (auto id : members) cyclic[id] = true;
      });
    }
    return !cyclic[site];
  };
  const auto prepare_address = [&](std::uint32_t writer, unsigned reg) {
    const auto address = resolve_address({writer, static_cast<std::uint8_t>(reg)});
    if (!address || address->index || address->origin.sample != Sample::kLocal) return;
    const auto site = address->origin.writer - 1;
    auto base = direct(site);
    if (!base || (site == writer - 1 && (base->kind == Source::Kind::kStackPointer ||
                                         points[site].operation->op == Op::kConstant))) return;
    base->value += address->addend;
    ReadingOrigins::PrepareValue(prepared, writer - 1, *base, site, single);
  };
  std::vector<LocalArgument> result;
  for (auto& call : calls) {
    const auto site = static_cast<std::uint32_t>(call.offset / 4);
    // BLR reads its operand before replacing the link register.
    if (call.target_register && *call.target_register < roles.size) {
      if (const auto origin = sources[site][*call.target_register]) {
        if (auto state = state_source(*origin)) {
          region.target_states.push_back({call.offset, *state});
        } else {
          const auto prior = origin->writer - 1;
          if (auto part = detail::PointerResult(*points[prior].operation, origin->reg, roles)) {
            call.target_load = TargetOperand(points[prior], prior, roles, *part);
            call.target_base_source = base_source(prior);
          }
        }
      }
    }
    for (unsigned reg = 0; reg < roles.size; ++reg) {
      const auto writer = states[site].before[reg];
      if (!call.tail && reg == roles.link) continue;
      if (!writer) {
        const auto& constants = states[site].constants;
        if (constants.Has(reg) && joined.size() < UINT32_MAX) {
          joined.push_back(constants.words[reg]);
          result.emplace_back(site, reg, static_cast<std::uint32_t>(joined.size())).joined_input = true;
        }
        continue;
      }
      prepare_address(writer, reg);
      result.emplace_back(site, reg, writer);
    }
  }
  for (std::size_t i = 0; i < demand.size(); ++i) {
    const auto [site, part] = demand[i];
    region.target_base_loads.push_back({TargetOperand(points[site], site, roles, part), base_source(site)});
  }
  // A failed intersection is not a source. Keep the individual normal
  // inputs to the merge in a separate, non-executable projection. The
  // first demand builds a reverse edge index, never a copy of the graph.
  using Join = artifact::JumpRegion::BaseJoin;
  using Incoming = Join::Incoming;
  using Edge = Incoming::Edge;
  struct Predecessor { std::size_t site; Edge edge; };
  std::pmr::multimap<std::size_t, Predecessor> incoming(&scratch);
  using Slot = std::pair<std::size_t, unsigned>;
  std::pmr::map<Slot, std::optional<Join::Reference>> paths(&scratch);
  std::pmr::vector<Slot> work(&scratch), path(&scratch);
  const auto index_edges = [&] {
    for (auto offset : entries)
      incoming.emplace(offset / 4, Predecessor{offset / 4, Edge::kLanding});
    for (std::size_t site = 0; site < points.size(); ++site) {
      if (!states[site].reached) continue;
      successors(site, [&](unsigned, ir::FlowEdgeKind kind, std::size_t next) {
        const auto edge = kind == ir::FlowEdgeKind::kTaken ? Edge::kTaken :
                          points[site].operation->op == Op::kCall ? Edge::kResume : Edge::kFallthrough;
        incoming.emplace(next, Predecessor{site, edge});
      });
    }
  };
  const auto offset_of = [&](std::size_t site) { return points[site].Word(site) * 4; };
  // A synthetic landing labels each register with itself. Applying the
  // same transfer tells us whether the output depends on an input slot,
  // comes from a new definition, or lost its identity altogether.
  const auto input_of = [&](std::size_t site, unsigned reg) {
    return transfer(site, live_state(0)).sources[reg];
  };
  const auto find_join = [&](Slot slot) -> std::optional<Join::Reference> {
    path.clear();
    std::optional<Join::Reference> ref;
    for (;;) {
      const auto [it, fresh] = paths.try_emplace(slot);
      if (!fresh) {
        ref = it->second;
        break;
      }
      path.push_back(slot);
      const auto [site, reg] = slot;
      const auto [first, last] = incoming.equal_range(site);
      if (first == last) break;
      if (std::next(first) != last) {
        ref = Join::Reference{work.size()};
        work.push_back(slot);
        region.target_base_joins.push_back({offset_of(site), reg, {}, {}});
        break;
      }
      const auto pred = first->second;
      if (pred.edge == Edge::kLanding) break;
      const auto input = input_of(pred.site, reg);
      if (!input || input->sample != Sample::kLanding) break;
      slot = {pred.site, input->reg};
    }
    for (const auto& key : path) paths.at(key) = ref;
    return ref;
  };
  const auto collect = [&](const artifact::TargetLoadOperand& load) {
    if (load.stack || sources[load.offset / 4][load.base]) return;
    if (incoming.empty()) index_edges();
    if (const auto ref = find_join({load.offset / 4, load.base})) {
      auto& loads = region.target_base_joins[ref->index].loads;
      loads.push_back(load.offset);
    }
  };
  for (const auto& call : calls)
    if (call.target_load && !call.target_base_source) collect(*call.target_load);
  for (const auto& load : region.target_base_loads)
    if (!load.base_source) collect(load.operand);
  // Append upstream joins on demand. References, including loop backedges,
  // are stable indices. Never retain a vector reference across insertion.
  for (std::size_t id = 0; id < work.size(); ++id) {
    const auto [site, reg] = work[id];
    auto& loads = region.target_base_joins[id].loads;
    std::ranges::sort(loads);
    loads.erase(std::unique(loads.begin(), loads.end()), loads.end());
    const auto [first, last] = incoming.equal_range(site);
    for (auto it = first; it != last; ++it) {
      const auto [prior, edge] = it->second;
      Incoming row{edge, offset_of(prior), {}};
      if (edge == Edge::kLanding) {
        row.value = Source{0, Source::Kind::kLanding, static_cast<std::uint8_t>(reg)};
      } else if (auto input = input_of(prior, reg)) {
        if (input->sample == Sample::kLanding) {
          const auto slot = input->reg;
          input = sources[prior][slot];
          if (!input)
            if (const auto ref = find_join({prior, slot})) row.value = *ref;
        }
        if (const auto address = input ? resolve_address(*input) : std::nullopt) {
          if (auto base = describe_address(*input, *address)) row.value = *base;
          else {
            const auto writer = address->origin.writer - 1;
            if (auto part = detail::PointerResult(*points[writer].operation, address->origin.reg, roles))
              row.value = Join::Load{TargetOperand(points[writer], writer, roles, *part),
                                     address->addend, address->index};
          }
        }
      }
      region.target_base_joins[id].incoming.push_back(std::move(row));
    }
  }
  return result;
}

std::optional<artifact::JumpRegion> CallIndex::RecoverJumpRegion(
    std::size_t index, std::span<const std::size_t> offsets) const {
  const auto code = EntryBytes(index);
  if (code.empty() || offsets.empty() || !functions_[index].refusal.empty()) return {};
  Flow flow;
  if (detail::PrepareFlow(code, flow, {}, functions_[index].embedded_data)) return {};
  const auto start = std::get<artifact::VirtualAddress>(functions_[index].start);
  const auto valid = [&](std::size_t at) {
    return at < code.size() && !(at % 4) && !flow.graph[at / 4].overlaps_data;
  };
  // An ordinary call at the exact end may publish a nonlocal link. A
  // direct jump outside the range can transfer without changing the link.
  // Neither arm of an unverified conditional is committed.
  ReadingLimits::Stops decode_stops;
  const Decoder bounded = [&](std::uint32_t word, std::size_t at) -> Decoded {
    auto decoded = target_.decode(word, at);
    if (const auto* failure = std::get_if<Failure>(&decoded)) {
      decode_stops.push_back({at, failure->reason});
      return Operation{Op::kRegionExit};
    }
    const auto& op = std::get<Operation>(decoded);
    if (op.TransformsLink() || op.UnknownStorageEffect())
      return Operation{Op::kRegionExit};
    // Preserve the physical operand. ExtendFlow cuts discovery at BR and
    // never follows its placeholder displacement or adds candidate edges.
    if (op.register_target && op.op != Op::kCall) {
      if (op.PlainJump() && op.left < target_.roles.size && op.left != target_.roles.zero)
        return decoded;
      return Operation{Op::kRegionExit};
    }
    if (op.op == Op::kSoftwareBreakpoint || op.op == Op::kUndefinedInstruction) return decoded;
    if (op.op == Op::kCall &&
        (op.AuthenticatesTarget() || op.relocated_call ||
         (!op.register_target && !detail::RelativeTarget(start.value + at, op.displacement))))
      return Operation{Op::kRegionExit};
    const auto path = LocalPath(op.op);
    if (op.op == Op::kCall && at + 4 == code.size()) return decoded;
    if ((path == ir::NormalPath::kTerminal && !op.PlainReturn()) ||
        (ir::HasNext(path) && !valid(at + 4))) return Operation{Op::kRegionExit};
    if (ir::HasTaken(path)) {
      const auto destination = detail::RelativeTarget(at, op.displacement);
      if ((!destination || *destination >= code.size()) && op.PlainJump() &&
          !(op.displacement % 4) && detail::RelativeTarget(start.value + at, op.displacement))
        return decoded;
      if (!destination || !valid(*destination)) return Operation{Op::kRegionExit};
    }
    return decoded;
  };
  const bool rebased = model_ == AddressModel::kRebased;
  const CodeBase base = rebased ? CodeBase{FunctionBase{index}} : CodeBase{start};
  ControlLayout layout;
  layout.points.resize(flow.graph.size());
  layout.jump_entries = offsets;
  ReadingLimits limits;
  std::size_t previous = 0;
  for (auto at : offsets) {
    if (at < previous || !valid(at)) return {};
    previous = at + 4;
    layout.points[at / 4].label = true;
    if (!flow.graph[at / 4].operation &&
        detail::ExtendFlow(code, bounded, flow, base, at / 4, nullptr, &limits)) return {};
  }
  std::vector<artifact::RecoveryEvidence::JumpBoundary> jumps;
  std::vector<artifact::ReadingCall> requests;
  std::vector<std::size_t> stops;
  for (std::size_t i = 0; i < flow.graph.size(); ++i) {
    const auto& point = flow.graph[i];
    if (!point.operation) continue;
    if (point.operation->op == Op::kBranch && point.operation->register_target) {
      jumps.push_back({i * 4, point.operation->left});
      stops.push_back(i * 4);
      continue;
    }
    if (point.operation->op == Op::kRegionExit) stops.push_back(i * 4);
    if (point.operation->op == Op::kCall || point.operation->op == Op::kTailCall) {
      const auto& op = *point.operation;
      artifact::ReadingCall call{i * 4, op.op == Op::kTailCall};
      call.image_relative = rebased;
      if (op.register_target) {
        call.target_register = op.left;
      } else {
        const auto address = detail::RelativeTarget(start.value + call.offset, op.displacement);
        if (!address) return {};
        call.address = artifact::VirtualAddress{*address};
        DescribeFirstHop(call);
      }
      requests.push_back(call);
    }
    if (ir::HasTaken(LocalPath(point.operation->op)) && point.target != i + 1)
      layout.points[point.target].label = true;
  }
  if ((stops.size() == flow.instructions && jumps.empty()) ||
      requests.size() != flow.calls.size() || flow.has_register_jumps != !jumps.empty()) return {};
  if (limits.resume_outside) {
    if (requests.empty() || requests.back().tail || requests.back().offset != code.size() - 4)
      return {};
    // As in the open reading, the marker witnesses the link only. Never
    // count it as a decoded instruction, landing or pre-transfer stop.
    flow.graph.emplace_back().operation.emplace(Op::kRegionExit);
    layout.points.emplace_back();
    layout.jump_range_exit = true;
  }
  if (!requests.empty() || !jumps.empty()) {
    layout.jump_registers = !jumps.empty();
    layout.open_call_base = start.value;
    if (rebased) layout.open_image_function = index;
  }
  artifact::JumpRegion region{{}, flow.instructions - stops.size(), std::move(stops),
                              std::move(requests), limits.resume_outside, std::move(jumps)};
  layout.reading_calls = region.requests;
  ReadingOrigins::PreparedValues prepared;
  std::vector<std::uint64_t> joined;
  const auto producers = JumpProducers(flow.graph, offsets, target_.roles, region, prepared, joined);
  const ReadingOperands operands{producers, region.inputs, prepared, joined};
  StructuredFunction projection{flow.graph, layout, flow.instructions, target_.data_order};
  projection.jump_operands = &operands;
  auto result = target_.render(projection);
  auto* source = std::get_if<Source>(&result);
  if (!source) return {};
  std::ranges::sort(decode_stops, {}, &artifact::RecoveryEvidence::InstructionBoundary::offset);
  region.text = std::move(source->text);
  region.decode_stops = std::move(decode_stops);
  return region;
}

std::optional<artifact::EntryRegion> CallIndex::RecoverEntry(std::size_t index) const {
  const auto code = EntryBytes(index);
  if (code.empty()) return {};
  const auto& fn = functions_[index];
  if (!fn.refusal.empty() && fn.evidence != artifact::Evidence::kDefinedFunction) return {};
  const auto* address = std::get_if<artifact::VirtualAddress>(&fn.start);
  // Rebuild reachability from the entry. No edge, call summary or register
  // observation from the failed full graph is valid in this projection.
  const CodeBase base = model_ == AddressModel::kFixed ? CodeBase{*address}
                                                       : CodeBase{FunctionBase{index}};
  Flow flow;
  using Stop = artifact::EntryStop;
  std::vector<Stop> stops;
  std::uint32_t target_registers = 0;
  const auto service = target_.environment.service_register;
  bool has_body = false;
  const Decoder bounded = [&](std::uint32_t word, std::size_t offset) -> Decoded {
    auto decoded = target_.decode(word, offset);
    const auto* op = std::get_if<Operation>(&decoded);
    if (!op) return decoded;
    // A resuming supervisor may leave the known extent. Stop *before*
    // the transfer, without manufacturing a no-return edge or a callee.
    if (op->op == Op::kSupervisorCall && code.size() - offset == 4) {
      stops.push_back({offset, Stop::Kind::kSupervisor, artifact::SupervisorDestination{op->value}});
      if (!op->value && service && *service < 32)
        flow.stop_selector = static_cast<std::uint8_t>(*service);
      return Operation{Op::kRegionExit};
    }
    if (op->op == Op::kBranch && !op->register_target) {
      const auto destination = detail::RelativeTarget(offset, op->displacement);
      if (destination && *destination < code.size()) return decoded;
    } else if (op->op != Op::kCall && op->op != Op::kBranch) {
      has_body |= op->op != Op::kNop;
      return decoded;
    }
    const auto kind = op->op == Op::kCall ? Stop::Kind::kCall : Stop::Kind::kJump;
    if (op->register_target) {
      stops.push_back({offset, kind,
                       artifact::RegisterDestination{op->left, op->AuthenticatesTarget()}});
      if (!op->AuthenticatesTarget() && op->left < 32 && op->left != target_.roles.zero) {
        target_registers |= 1u << op->left;
        Operation boundary{Op::kRegionExit};
        boundary.register_target = true;
        boundary.left = op->left;
        return boundary;
      }
    } else {
      artifact::RelativeDestination operand{op->displacement, {}};
      if (auto va = detail::RelativeTarget(address->value + offset, op->displacement))
        operand.address = artifact::VirtualAddress{*va};
      stops.push_back({offset, kind, operand});
    }
    return Operation{Op::kRegionExit};
  };
  if (DecodeFlow(code, bounded, flow, base, {}, fn.embedded_data) ||
      stops.empty() || !has_body || !flow.calls.empty())
    return {};
  std::ranges::sort(stops, {}, &Stop::offset);
  return SolveEntry(flow, std::move(stops), target_registers);
}

// Every projection must first prove a unique plain pointer read.
// Read operands from the defining site, never from the later transfer.
static artifact::TargetLoadOperand TargetOperand(const Point& point, std::size_t site,
                                                const RegisterRoles& roles, artifact::LoadPart part) {
  const auto& op = *point.operation;
  artifact::TargetLoadOperand load{
      point.Word(site) * 4, op.AccessDisplacement(part == artifact::LoadPart::kSecond ? op.memory.bits / 8 : 0),
      static_cast<std::uint8_t>(op.left)};
  load.stack = op.memory.stack;
  load.part = part;
  if (op.memory.Indexed() && op.right != roles.zero) {
    load.index = static_cast<std::uint8_t>(op.right);
    load.index_width = op.right_extension.width;
    load.index_signed = op.right_extension.sign;
    load.scale = static_cast<std::uint8_t>(1u << op.distance);
  }
  return load;
}

// A register predicate describes the value reaching the stop, independently
// of the load or input that supplied it. Replays must retract a prior proof
// when a new predecessor reaches the same block without the guard.
static void ProveNonzeroTargets(const Flow& flow, const RegisterRoles& roles,
                                std::span<artifact::EntryStop> stops) {
  // For each register, overapproximate the NZCV tuples possible when
  // that register is zero. An empty set excludes zero independently of
  // subsequent flag writes. Never combine operands from different paths.
  struct State {
    std::array<detail::FlagSet, 32> flags;
    // If a result is nonzero, these live registers must also be nonzero.
    // The converse need not hold, in particular after narrowing a word.
    std::array<std::uint32_t, 32> required{};

    void Constrain(unsigned reg, detail::FlagSet allowed) {
      for (auto mask = required[reg]; mask; mask &= mask - 1)
        flags[std::countr_zero(mask)] &= allowed;
    }

    void Write(unsigned reg, std::uint32_t inputs = 0) {
      const auto bit = std::uint32_t{1} << reg;
      for (auto& mask : required) mask &= ~bit;
      required[reg] = inputs | bit;
      flags[reg] = UINT16_MAX;
    }
  };
  constexpr auto any = std::numeric_limits<detail::FlagSet>::max();
  State initial;
  initial.flags.fill(any);
  for (unsigned reg = 0; reg < initial.required.size(); ++reg)
    initial.required[reg] = std::uint32_t{1} << reg;
  const auto valid = [&](unsigned reg) {
    return reg < roles.size && reg < initial.flags.size() && reg != roles.zero;
  };
  const auto join = [](State& old, const State& incoming) {
    const auto before = old;
    for (std::size_t i = 0; i < old.flags.size(); ++i) {
      old.flags[i] |= incoming.flags[i];
      old.required[i] &= incoming.required[i];
    }
    return JoinResult{old.flags != before.flags || old.required != before.required};
  };
  const auto requirements = [&](const State& zero, unsigned reg) {
    return reg == roles.zero ? UINT32_MAX : valid(reg) ? zero.required[reg] : 0u;
  };
  const auto update_flags = [&](const Operation& op, State& zero) {
    // Under the hypothesis that r is zero, every input requiring r is
    // zero too. Read the old relationships before killing the destination.
    const auto left = requirements(zero, op.left);
    const auto right = op.immediate ? 0u : requirements(zero, op.right);
    // Plain flag writers ignore incoming NZCV. During this transfer only,
    // reuse the evaluation for each pair of known-zero/unknown operands.
    const bool reads_flags = detail::ConditionalCompare(op.op) || detail::UsesCarry(op.op) ||
                             detail::UpdatesFlags(op.op);
    std::array<detail::FlagSet, 4> evaluated{};
    for (unsigned r = 0; r < zero.flags.size(); ++r) {
      auto& prior = zero.flags[r];
      if (!prior) continue;
      const auto index = ((left >> r) & 1u) | (((right >> r) & 1u) << 1);
      if (!reads_flags && evaluated[index]) {
        prior = evaluated[index];
        continue;
      }
      constexpr std::optional<std::uint64_t> known_zero{0};
      const auto lhs = index & 1 ? known_zero : std::nullopt;
      const auto rhs = index & 2 ? known_zero : std::nullopt;
      prior = DiscoveryFlags(op, roles, prior, lhs, op.immediate ? std::optional{op.value} : rhs, {});
      if (!reads_flags) evaluated[index] = prior;
    }
  };
  const auto transfer = [&](std::size_t i, const Operation& op, State& zero) -> std::string_view {
    if (op.op == Op::kRegionExit && op.register_target) {
      const auto offset = flow.graph[i].Word(i) * 4;
      const auto it = std::ranges::lower_bound(stops, offset, {}, &artifact::EntryStop::offset);
      if (it != stops.end() && it->offset == offset) {
        auto* reg = std::get_if<artifact::RegisterDestination>(&it->destination);
        if (reg && !reg->authenticated && reg->number == op.left)
          reg->proven_nonzero = valid(op.left) && !zero.flags[op.left];
      }
    } else if (!Branch(op.op) && !op.PreservesRegisterFile()) {
      if (op.PlainIntegerTransfer() || op.PlainVectorDataTransfer()) {
        detail::VisitTransferWrites(op, [&](unsigned reg, detail::TransferWrite) {
          if (valid(reg)) zero.Write(reg);
        });
      } else if (const auto inputs = detail::ScalarTransfer::Describe(op, roles);
                 op.op == Op::kRelativeAddress || inputs) {
        if (op.flags) update_flags(op, zero);
        if (valid(op.dst)) {
          const bool copy = op.bits == 64 && op.RegisterMove(roles.zero) && valid(op.right);
          if (copy && op.dst == op.right) return {};
          if (copy) {
            const auto source = zero.required[op.right];
            const auto flags = zero.flags[op.right];
            zero.Write(op.dst, source);
            zero.flags[op.dst] = flags;
            // A full copy also inherits every guard on its source.
            for (auto& mask : zero.required)
              if (mask & (1u << op.right)) mask |= 1u << op.dst;
          } else {
            std::uint32_t required = 0;
            // Hypothesize a zero operand. Leave unrelated operands unknown,
            // including the accumulator of a multiply-add.
            for (unsigned n = 0; inputs && n < inputs->count; ++n) {
              const auto reg = inputs->inputs[n];
              if (!valid(reg)) continue;
              unsigned missing = 0;
              for (unsigned k = 0; k < inputs->count; ++k)
                if (inputs->inputs[k] != reg && inputs->inputs[k] != roles.zero)
                  missing |= 1u << k;
              if (detail::ExactScalarValue(op, *inputs, {}, missing) == 0)
                required |= zero.required[reg];
            }
            zero.Write(op.dst, required);
          }
          if (op.flags) zero.Constrain(op.dst, detail::conditions[0]);  // A zero result sets Z.
        }
      } else if (detail::Selects(op.op) && valid(op.dst) && op.GeneralData() &&
                 op.condition < detail::conditions.size() && !op.left_stack && !op.right_stack &&
                 (op.bits == 32 || op.bits == 64)) {
        // Read both arms before replacing an aliased destination. Only
        // full-width identity and negation reflect zero in both directions.
        const auto source = [&](unsigned reg) {
          return op.bits == 64 && valid(reg) ? zero.flags[reg] : any;
        };
        const bool preserves = op.op == Op::kSelect || op.op == Op::kSelectNegate;
        auto alternative = preserves ? source(op.right) : any;
        if (op.right == roles.zero && detail::SelectAlternative(op, 0) != 0) alternative = 0;
        const auto yes = detail::BranchFlags(op.condition, true);
        const auto no = detail::BranchFlags(op.condition, false);
        const auto result = (source(op.left) & yes) | (alternative & no);
        // A zero arm can never supply a nonzero result. Otherwise both
        // arms must imply the same live input, even for a narrow result.
        const auto common = preserves ? requirements(zero, op.left) & requirements(zero, op.right) : 0u;
        zero.Write(op.dst, common);
        zero.flags[op.dst] = result;
      } else if (LocalRegisterEffect(op)) {
        if (op.flags) update_flags(op, zero);
        if (op.GeneralData() && valid(op.dst)) {
          zero.Write(op.dst);
          if (op.op == Op::kReadFlags) zero.flags[op.dst] = detail::Tuple(0);
          if (op.flags && detail::UsesCarry(op.op)) zero.flags[op.dst] &= detail::conditions[0];
        }
      } else {
        zero = initial;
      }
    }
    return {};
  };
  const auto edge = [&](const Operation& op, ir::FlowEdgeKind kind, State& zero) {
    // A nonzero low word or a single set bit implies a nonzero full word.
    // The converse does not hold, so a clear bit supplies no new fact.
    const bool taken = kind == ir::FlowEdgeKind::kTaken;
    if (op.op == Op::kConditional && op.condition < detail::conditions.size()) {
      const auto selected = detail::BranchFlags(op.condition, taken);
      for (auto& flags : zero.flags) flags &= selected;
    } else if (valid(op.left) &&
               ((op.op == Op::kZero && !taken) || (op.op == Op::kNonzero && taken) ||
                (op.op == Op::kBitClear && !taken) || (op.op == Op::kBitSet && taken))) {
      zero.Constrain(op.left, 0);
    }
  };
  // Neither transfer nor intersection can fail.
  (void)detail::Propagate(flow, initial, join, transfer, artifact::Stage::kControl, nullptr, edge);
}

std::optional<artifact::EntryRegion> CallIndex::SolveEntry(
    Flow& flow, std::vector<artifact::EntryStop> stops, std::uint32_t target_registers) const {
  detail::CallEffects effects;
  effects.entry_region = true;
  effects.entry_stops = stops;
  if (target_registers) ProveNonzeroTargets(flow, target_.roles, stops);
  artifact::EntryRegion::StopStatement statement;
  std::vector<artifact::TargetLoad> prior_loads;
  artifact::TargetSources target_sources;
  if (stops.size() == 1 && stops.front().kind == artifact::EntryStop::Kind::kSupervisor &&
      flow.boundaries.return_site && std::ranges::all_of(flow.graph, [](const auto& point) {
        if (!point.operation) return true;
        const auto& op = *point.operation;
        if (op.op == Op::kRegionExit || op.op == Op::kSupervisorCall) return true;
        return !op.TransformsLink() && !op.UnknownStorageEffect() &&
               (LocalPath(op.op) != ir::NormalPath::kTerminal || op.PlainReturn());
      })) effects.stop_statement = &statement;
  if (target_registers || flow.stop_selector) {
    // Use only the prefix projection, including its own Phi and stack
    // definitions. The ABI walk consumes the same sealed register facts.
    const auto environment = flow.boundaries.needs_selector ? target_.environment.registers : 0u;
    const auto stop_registers = flow.stop_selector ? 1u << *flow.stop_selector : 0u;
    const auto& facts = flow.sealed_reads.emplace(
        ProveRegisterReads(flow, target_.roles, {}, target_registers, {}, environment | stop_registers,
                           target_registers != 0));
    using Purpose = RegisterFacts::Purpose;
    const auto address = [&](std::uint64_t value, std::optional<std::uint64_t> pc) {
      artifact::TargetLoad::TableBase base{value};
      if (pc) {
        const auto& anchor = flow.graph[*pc];
        base.pc_offset = anchor.Word(*pc) * 4;
        base.alignment_shift = anchor.operation->distance;
      }
      return base;
    };
    const auto entry_address = [&](std::size_t site) -> std::optional<artifact::TargetLoad::TableBase> {
      const auto base = facts.At(site, Purpose::kEntryAddress);
      if (!base) return {};
      return address(*base, facts.At(site, Purpose::kEntryAnchor));
    };
    // Publish only sources reachable from successful stops. Failed
    // alternatives cannot leave orphan loads in the exported projection.
    PhaseArena scratch;
    std::pmr::vector<std::uint32_t> sources(&scratch);
    std::pmr::vector<std::uint32_t> published(facts.target_sources.size(), UINT32_MAX, &scratch);
    const auto intern_source = [&](std::uint32_t source) {
      auto& id = published[source];
      if (id == UINT32_MAX) {
        id = static_cast<std::uint32_t>(sources.size());
        sources.push_back(source);
      }
      return id;
    };
    const auto operand = [&](std::size_t site, artifact::LoadPart part = artifact::LoadPart::kSingle) {
      artifact::TargetLoad load{TargetOperand(flow.graph[site], site, target_.roles, part)};
      if (load.index_width) load.index_upper = facts.At(site, Purpose::kTableIndexUpper);
      load.table_base = entry_address(site);
      if (!load.table_base) {
        if (const auto id = facts.At(site, Purpose::kTableEntryBase))
          load.entry_base = facts.entry_addresses[*id];
        else if (const auto source = facts.At(site, Purpose::kTableBaseSource))
          load.base_source = intern_source(static_cast<std::uint32_t>(*source));
      }
      return load;
    };
    // Intern by physical result, not by address. Publish the ID before
    // following its input so shared tails are expanded at most once.
    using Result = std::pair<std::size_t, artifact::LoadPart>;
    std::pmr::map<Result, std::size_t> ids(&scratch);
    std::pmr::vector<Result> pending(&scratch);
    const auto intern_load = [&](std::size_t site, artifact::LoadPart part) {
      const Result key{site, part};
      const auto [it, fresh] = ids.try_emplace(key, pending.size());
      if (fresh) pending.push_back(key);
      return it->second;
    };
    const auto base_operand = [&](std::size_t site, artifact::LoadPart part) {
      auto load = operand(site, part);
      if (const auto* prior = facts.Find(site, Purpose::kTableBaseLoad))
        load.base_read = intern_load(prior->value, prior->part);
      return load;
    };
    for (auto& stop : stops) {
      if (auto* supervisor = std::get_if<artifact::SupervisorDestination>(&stop.destination)) {
        if (flow.stop_selector)
          supervisor->service = facts.At(stop.offset / 4, RegisterFacts::Purpose::kStopConstant,
                                         *flow.stop_selector);
        continue;
      }
      auto* reg = std::get_if<artifact::RegisterDestination>(&stop.destination);
      if (!reg || reg->authenticated) continue;
      reg->proven_nonzero |= facts.At(stop.offset / 4, Purpose::kTargetOneBits).has_value();
      reg->address_expression = entry_address(stop.offset / 4);
      const auto target_load = [&](std::size_t site, artifact::LoadPart part = artifact::LoadPart::kSingle) {
        if (const auto* base = facts.Find(site, Purpose::kTableBaseLoad))
          reg->base_load = base_operand(base->value, base->part);
        return operand(site, part);
      };
      if (const auto origin = facts.At(stop.offset / 4, RegisterFacts::Purpose::kEntryTarget)) {
        reg->entry_register = static_cast<unsigned>(*origin);
      } else if (const auto* read = facts.Find(stop.offset / 4, RegisterFacts::Purpose::kTargetLoad)) {
        reg->load = target_load(read->value, read->part);
      } else if (const auto source = facts.At(stop.offset / 4, Purpose::kTargetSource)) {
        reg->target_source = intern_source(static_cast<std::uint32_t>(*source));
      } else if (stop.kind == artifact::EntryStop::Kind::kJump) {
        const auto exit = stop.offset / 4;
        const auto site = facts.At(exit, Purpose::kRelativeLoad);
        if (!site) continue;
        const auto operation_site = *facts.At(exit, Purpose::kRelativeOperation);
        const auto& point = flow.graph[operation_site];
        const auto& operation = *point.operation;
        const auto& memory = flow.graph[*site].operation->memory;
        // Full-width arithmetic has identical bits for either signedness.
        // Interpret file displacements as signed so backward edges survive.
        const bool sign = memory.bits == 64 ||
            (operation.right_extension.width == memory.bits ? operation.right_extension.sign : memory.sign);
        reg->relative_target.emplace(artifact::RelativeTableTarget{
            target_load(*site), address(*facts.At(exit, Purpose::kRelativeBase), facts.At(exit, Purpose::kRelativeAnchor)),
            point.Word(operation_site) * 4, memory.bits, operation.distance, sign, operation.op == Op::kSub});
      }
    }
    const auto publish_source = [&](std::uint32_t index) {
      std::visit([&](const auto& source) {
        using T = std::decay_t<decltype(source)>;
        if constexpr (std::is_same_v<T, RegisterFacts::SourceLoad>) {
          const auto& point = flow.graph[source.site];
          const auto& op = *point.operation;
          if (op.memory.bits < 64) {
            target_sources.nodes.emplace_back(artifact::TargetSources::ScalarRead{
                base_operand(source.site, source.part),
                op.memory.bits, op.bits, op.memory.sign});
          } else {
            target_sources.nodes.emplace_back(artifact::TargetSources::Read{intern_load(source.site, source.part)});
          }
        } else if constexpr (std::is_same_v<T, artifact::TargetSources::Binary>) {
          auto binary = source;
          binary.left = intern_source(source.left);
          binary.right = intern_source(source.right);
          target_sources.nodes.emplace_back(binary);
        } else if constexpr (std::is_same_v<T, artifact::TargetSources::Merge>) {
          artifact::TargetSources::Merge merge;
          for (auto input : source.inputs) merge.inputs.push_back(intern_source(input));
          target_sources.nodes.emplace_back(std::move(merge));
        } else {
          target_sources.nodes.emplace_back(source);
        }
      }, facts.target_sources[index]);
    };
    // A source may reference an earlier load, whose base can itself be
    // computed. Both queues intern before expansion, including loop edges.
    while (target_sources.nodes.size() < sources.size() || prior_loads.size() < pending.size()) {
      while (target_sources.nodes.size() < sources.size())
        publish_source(sources[target_sources.nodes.size()]);
      while (prior_loads.size() < pending.size()) {
        const auto [site, part] = pending[prior_loads.size()];
        prior_loads.push_back(base_operand(site, part));
      }
    }
  }
  auto result = solve_(flow, target_, effects);
  auto* source = std::get_if<Source>(&result);
  if (!source) return {};
  return artifact::EntryRegion{std::move(source->text), flow.instructions - stops.size(),
                               std::move(stops), std::move(source->mapping_requests),
                               !effects.other_terminal, statement, std::move(prior_loads),
                               std::move(target_sources)};
}

static bool SupportsCheckedReturn(const Operation& op, bool allow_tail) {
  const bool checked_tail = allow_tail && op.op == Op::kTailCall &&
      (op.PlainDirectCall() || (op.register_target && !op.AuthenticatesTarget()));
  // A synchronous trap has no normal continuation. The solver still
  // requires a separate reachable return or validated returning tail.
  if ((LocalPath(op.op) == ir::NormalPath::kTerminal && !op.PlainReturn() &&
       !checked_tail && !SynchronousTrap(op.op)) ||
      op.TransformsLink() || op.relocated_call || op.UnknownStorageEffect()) return false;
  if (!op.WritesMemory() || op.memory.stack) return true;
  return op.CheckableFieldStore();
}

std::optional<artifact::GuardedDispatch> CallIndex::RecoverDispatch(
    std::size_t index, std::span<const std::size_t> candidates,
    std::span<const std::size_t> checked_entries,
    std::span<const artifact::DispatchProposal> additional,
    std::optional<artifact::RecoveryEvidence::JumpBoundary> tail) const {
  if (!summaries_ || model_ != AddressModel::kFixed || index >= functions_.size()) return {};
  const auto* start = DispatchEntry(index);
  if (!start || !functions_[index].calls.empty()) return {};
  using Guarantee = ir::CallGuarantee;
  // An empty contract denotes an actual checked dependency. A missing
  // contract means there is no eligible implementation for this projection.
  auto contract = [&](std::size_t id) -> std::optional<ir::CallContract> {
    if (!checked_entries.empty() && std::ranges::binary_search(checked_entries, id))
      return ir::CallContract{};
    auto snapshot = summaries_[id].load(std::memory_order_acquire);
    // A first query need not follow a source export. Only an empty slot
    // demands the ordinary closed walk. Neither a failed proof nor an SCC
    // reservation is an invitation to speculate about a guarded target.
    if (snapshot.Status() == Summary::kUnknown && !snapshot.IsComponent()) {
      (void)RecoverRoot(id, nullptr);
      snapshot = summaries_[id].load(std::memory_order_acquire);
    }
    const auto facts = snapshot.Contract();
    if (!facts.Proves(Guarantee::kReturnConvention)) return std::nullopt;
    return facts;
  };
  const auto& fn = functions_[index];
  Flow flow;
  if (candidates.empty()) return {};
  if (tail) {
    // Only the matched arm is a call. Decode into the private dispatch
    // projection, leaving the original jump and closed summary untouched.
    if (tail->offset % 4) return {};
    bool observed = false;
    const Decoder guarded = [&](std::uint32_t word, std::size_t offset) -> Decoded {
      auto decoded = target_.decode(word, offset);
      auto* op = std::get_if<Operation>(&decoded);
      if (offset == tail->offset && op && op->op == Op::kBranch && op->register_target &&
          op->left == tail->target_register && !op->AuthenticatesTarget() && !op->TransformsLink()) {
        op->op = Op::kTailCall;
        observed = true;
      }
      return decoded;
    };
    if (DecodeFlow(fn.code, guarded, flow, *start, {}, fn.embedded_data) ||
        !observed) return {};
    flow.calls.push_back(tail->offset / 4);
    flow.has_register_targets = true;
  } else if (DecodeFlow(fn.code, target_.decode, flow, *start, {}, fn.embedded_data)) return {};
  if (flow.has_register_jumps || flow.has_authenticated_calls ||
      flow.boundaries.environment_transfer || additional.size() >= flow.calls.size()) return {};
  // Bind all proposals before demanding any callee proof. The primary
  // group must identify exactly one remaining request, even if the same
  // register is read twice. Auxiliary groups are keyed by physical offset.
  for (std::size_t i = 0; i < additional.size(); ++i)
    if (additional[i].candidates.empty() || (i && additional[i - 1].offset >= additional[i].offset))
      return {};
  std::size_t primary = SIZE_MAX;
  std::vector<std::size_t> positions(additional.size(), SIZE_MAX);
  for (const auto call : flow.calls) {
    const auto view = ProjectCall(flow.graph[call], call);
    if (!view || view->inputs.operation.AuthenticatesTarget()) return {};
    // Direct tail calls have an independently resolved destination. They
    // forward completion after the ABI exit check, never resume locally.
    if (!view->HasLocalContinuation() && !view->inputs.operation.PlainDirectCall() &&
        (!tail || view->site.origin != tail->offset)) return {};
    const auto reg = view->inputs.TargetRegister();
    if (!reg) continue;
    if (*reg >= 32 || *reg == target_.roles.zero) return {};
    const auto it = std::ranges::lower_bound(additional, view->site.origin, {},
                                             &artifact::DispatchProposal::offset);
    if (it != additional.end() && it->offset == view->site.origin) {
      // Auxiliary groups describe ordinary returns only. A proposal must
      // never steal the designated tail and shift its targets to a BLR.
      if (!view->HasLocalContinuation() || *reg != it->target_register) return {};
      auto& position = positions[it - additional.begin()];
      if (position != SIZE_MAX) return {};
      position = call;
    } else {
      if (primary != SIZE_MAX || (tail && view->site.origin != tail->offset)) return {};
      primary = call;
    }
  }
  if (primary == SIZE_MAX || std::ranges::find(positions, SIZE_MAX) != positions.end() ||
      Resolve(index, flow, true)) return {};

  detail::CallEffects effects;
  effects.entry_region = true;
  std::vector<std::size_t> dependencies;
  auto resolve_targets = [&](std::span<const std::size_t> ids, bool forwards,
                             std::vector<artifact::DispatchTarget>& targets)
      -> std::optional<artifact::MatchedTargetGuarantees> {
    // Slots are ordered observations, but guards match addresses. Resolve
    // ownership before folding duplicates, never choose between alias owners.
    for (const auto id : ids) {
      if (id == index || (!targets.empty() && targets.back().function == id)) continue;
      const auto* address = DispatchEntry(id);
      if (!address || !DispatchDestination(forwards, *start, fn.code.size(), *address)) continue;
      targets.push_back({id, address->value});
    }
    if (targets.empty()) return {};
    std::ranges::sort(targets, {}, &artifact::DispatchTarget::address);
    const auto duplicates = std::ranges::unique(targets, {}, &artifact::DispatchTarget::address);
    const ir::CallTargets<artifact::DispatchTarget> proposed{
        {targets.begin(), duplicates.begin()}, ir::TargetEvidence::kCandidates};
    // Compact only the visited prefix. A guard and its contribution to the
    // meet use exactly one published snapshot, even for non-adjacent slots.
    std::size_t accepted = 0;
    const auto matched = proposed.Evaluate([&](artifact::DispatchTarget target)
                                              -> std::optional<ir::CallContract> {
      const auto facts = contract(target.function);
      if (!facts) return std::nullopt;
      target.checked_return = !facts->Proves(Guarantee::kReturnConvention);
      target.on_match = ProjectGuarantees(*facts);
      targets[accepted++] = target;
      return facts;
    });
    targets.resize(accepted);
    if (targets.empty()) return {};
    for (const auto& arm : targets)
      if (arm.checked_return) dependencies.push_back(arm.function);
    return ProjectGuarantees(matched.OnMatch());
  };
  auto bind = [&](std::size_t site, std::span<const artifact::DispatchTarget> targets, auto& group)
      -> std::optional<GuardedCall> {
    const auto& point = flow.graph[site];
    const auto view = ProjectCall(point, site);
    if (!view || targets.empty()) return {};
    const auto& op = view->inputs.operation;
    group.offset = view->site.origin;
    group.target_register = op.left;
    if (!group.on_match.preserves_caller_frame) effects.external_write_sites.push_back({site});
    return GuardedCall{&point, view->site, op.left, op.value,
                       {targets, ir::TargetEvidence::kCandidates}, view->transfer};
  };
  artifact::GuardedDispatch body{};
  body.image = functions_;
  body.caller = index;
  body.tail = tail.has_value();
  effects.dispatch_stops = &body.stops;
  const auto primary_facts = resolve_targets(candidates, body.tail, body.targets);
  if (!primary_facts) return {};
  body.on_match = *primary_facts;
  const auto first = bind(primary, body.targets, body);
  if (!first) return {};
  // The ordinary one-site path borrows the stack object directly.
  std::vector<GuardedCall> guards;
  effects.dispatch = {&*first, 1};
  if (!additional.empty()) {
    guards.reserve(additional.size() + 1);
    body.additional_sites.reserve(additional.size());
    // The proposal pool is immutable for this call. Equal registers or
    // overlapping subspans are not evidence of identical candidate sets.
    PhaseArena scratch;
    using Pool = std::span<const std::size_t>;
    const auto less = [](Pool a, Pool b) {
      return a.data() == b.data() ? a.size() < b.size() :
          std::less<const std::size_t*>{}(a.data(), b.data());
    };
    std::pmr::map<Pool, std::size_t, decltype(less)> owners(less, &scratch);
    for (std::size_t i = 0; i < additional.size(); ++i) {
      if (guards.size() == i && additional[i].offset > body.offset) guards.push_back(*first);
      const auto ids = additional[i].candidates;
      auto& group = body.additional_sites.emplace_back();
      if (!body.tail && ids.data() == candidates.data() && ids.size() == candidates.size()) {
        group.arms = std::size_t{0};
        group.on_match = body.on_match;
      } else if (auto [it, fresh] = owners.try_emplace(ids, i); !fresh) {
        group.arms = it->second + 1;
        group.on_match = body.additional_sites[it->second].on_match;
      } else {
        const auto facts = resolve_targets(ids, false, std::get<std::vector<artifact::DispatchTarget>>(group.arms));
        if (!facts) return {};
        group.on_match = *facts;
      }
      auto guard = bind(positions[i], body.AdditionalTargets(i), group);
      if (!guard) return {};
      guards.push_back(*guard);
    }
    if (guards.size() == additional.size()) guards.push_back(*first);
    effects.dispatch = guards;
  }
  for (const auto call : flow.calls) {
    if (flow.graph[call].operation->register_target) continue;
    const auto id = flow.graph[call].target;
    if (id == index || !DispatchEntry(id)) return {};
    const auto facts = contract(id);
    if (!facts) return {};
    if (!facts->Proves(Guarantee::kReturnConvention)) dependencies.push_back(id);
    if (!facts->Proves(Guarantee::kPreservesCallerFrame))
      effects.external_write_sites.push_back({call});
  }
  std::ranges::sort(dependencies);
  dependencies.erase(std::ranges::unique(dependencies).begin(), dependencies.end());
  effects.checked_dependencies = dependencies;
  ReturnChecks checks;
  if (!effects.external_write_sites.empty()) {
    // The callee itself returns normally, but may overwrite any live save
    // in this frame. Keep real loads and validate the enclosing return.
    if (target_.roles.link >= 32) return {};
    for (const auto& node : flow.graph) {
      if (!node.operation) continue;
      if (!SupportsCheckedReturn(*node.operation, true)) return {};
    }
    checks.general = std::uint32_t{1} << target_.roles.link;
    effects.return_checks = &checks;
  }
  auto result = solve_(flow, target_, effects);
  auto* source = std::get_if<Source>(&result);
  if (!source || !effects.has_return_path) return {};
  body.text = std::move(source->text);
  body.instructions = source->instructions;
  body.checked_registers = checks.general;
  body.checked_vector_low64 = checks.vector_low64;
  body.checked_dependencies = std::move(dependencies);
  return body;
}

// Share normal-edge traversal without conflating entry and resumption roots.
template<class Seed>
static std::vector<bool> NormalClosure(const Flow& flow, Seed seed) {
  PhaseArena scratch;
  NormalWalk<std::pmr::vector<std::size_t>> walk{
      std::vector<bool>(flow.graph.size()), std::pmr::vector<std::size_t>(&scratch)};
  seed([&](std::size_t site) { walk.Mark(flow, site); });
  while (!walk.work.empty()) walk.Expand(flow);
  return std::move(walk.reached);
}

template<class Mark>
static void MarkEnvironmentResumptions(const Flow& flow, Mark mark) {
  if (!flow.boundaries.environment_transfer) return;
  for (std::size_t i = 0; i < flow.graph.size(); ++i) {
    const auto& op = flow.graph[i].operation;
    if (op && op->EnvironmentTransfer() && ir::HasNext(flow.graph[i].NormalControl())) mark(i + 1);
  }
}

static bool SupportsSupervisorResumption(const Flow& flow, detail::CheckedReturns* checked) {
  if (std::ranges::any_of(flow.graph, [](const auto& point) {
        return point.operation && point.operation->EnvironmentTransfer() &&
               point.operation->op != Op::kSupervisorCall;
      })) return false;
  auto resumed = NormalClosure(flow, [&](auto mark) { MarkEnvironmentResumptions(flow, mark); });
  bool needs_frames = false;
  for (auto site : flow.calls) {
    if (!resumed[site]) continue;
    if (!checked) return false;
    const auto& op = *flow.graph[site].operation;
    if (!op.PlainDirectCall()) return false;
    // A tail has no local continuation. Bind its own checked entry or
    // strict return contract in advance(), after resolving the target.
    if (op.op == Op::kCall) needs_frames = true;
  }
  if (needs_frames) checked->pending_frames = std::move(resumed);
  return true;
}

static std::vector<bool> AfterResumption(const Flow& flow) {
  return NormalClosure(flow, [&](auto mark) {
    for (const auto site : flow.calls) {
      const auto view = ProjectCall(flow.graph[site], site);
      if (view && view->HasLocalContinuation()) mark(site + 1);
    }
    MarkEnvironmentResumptions(flow, mark);
  });
}

// The closed graph can lose an ordinary continuation after target binding.
// Keep physical IDs and the original operation at every surviving site.
// Only the removed operations and changed block IDs need rollback storage.
static Result SolveClosedCalls(CallFrame& frame, const Target& target, CallIndex::Solver solve) {
  auto& flow = frame.flow;
  const auto live = frame.frontier ? std::move(frame.frontier->walk.reached)
                                   : NormalClosure(flow, [](auto mark) { mark(0); });
  // A bypass may still reach the last word even after an earlier call
  // loses its continuation. Test the surviving edge, not just the site.
  if (frame.pending_resume && live.back() && ir::HasNext(flow.graph.back().NormalControl()))
    return frame.MissingResume();
  // An already consumed dependency must still have a reachable consumer.
  for (auto site : frame.Visited()) {
    const auto& point = flow.graph[site];
    if (!live[site])
      return Failure{point.Word(site) * 4, "unreachable_call_dependency", Stage::kControl};
    if (point.operation->register_target && !flow.IndependentRegisterCall(point))
      return Failure{point.Word(site) * 4, "unproven_register_target", Stage::kControl};
  }

  PhaseArena scratch;
  std::pmr::vector<std::pair<std::size_t, Operation>> retired(&scratch);
  std::pmr::vector<std::pair<std::size_t, std::size_t>> renamed(&scratch);
  const auto boundaries = flow.boundaries;
  const auto leaders = flow.leaders;
  flow.leaders = 1;
  flow.boundaries = {};
  for (std::size_t i = 0; i < flow.graph.size(); ++i) {
    auto& point = flow.graph[i];
    if (!point.operation) continue;
    if (point.leader) {
      const auto id = live[i] ? flow.leaders++ : 0;
      if (id != point.leader) {
        renamed.emplace_back(i, point.leader);
        point.leader = id;
      }
    }
    if (!live[i]) {
      retired.emplace_back(i, std::move(*point.operation));
      point.operation.reset();
      continue;
    }
    flow.boundaries.Observe(point);
  }
  const bool had_exit = flow.has_exit;
  flow.has_exit = true;  // At least one reachable call has no normal completion.
  flow.instructions -= retired.size();
  if (frame.frontier) flow.calls.swap(frame.frontier->sites);
  // Target identity is monotone under edge removal. Argument origins,
  // reloads and frame proofs belong to the old projection, however.
  auto prior_reads = std::exchange(flow.sealed_reads, std::nullopt);
  auto result = solve(flow, target, frame.effects);
  if (std::holds_alternative<Failure>(result)) {
    if (frame.frontier) flow.calls.swap(frame.frontier->sites);
    for (auto& [site, op] : retired) flow.graph[site].operation.emplace(std::move(op));
    for (auto [site, id] : renamed) flow.graph[site].leader = id;
    flow.sealed_reads = std::move(prior_reads);
    flow.has_exit = had_exit;
    flow.instructions += retired.size();
    flow.leaders = leaders;
    flow.boundaries = boundaries;
  } else if (frame.frontier) {
    frame.cursor = flow.calls.size();
    frame.frontier.reset();
  }
  return result;
}

namespace {
// Borrow one graph for both the reaching definitions and the normal
// resumption closure. No target address or binding is published here.
struct CallOrigins {
  const Flow& flow;
  const RegisterRoles& roles;
  std::vector<bool> resumed{};

  bool AfterReply(std::size_t site) {
    if (resumed.empty()) resumed = AfterResumption(flow);
    return resumed[site];
  }

  void Observe(artifact::ReadingCall& call, const RegisterFacts::Read& read) {
    using Purpose = RegisterFacts::Purpose;
    // The fresh definition identifies a memory event, never its contents.
    if ((read.purpose == Purpose::kTargetLoad || read.purpose == Purpose::kPreservedTargetLoad) &&
        read.value < flow.graph.size() && flow.graph[read.value].operation) {
      const auto load = TargetOperand(flow.graph[read.value], read.value, roles, read.part);
      if (read.purpose == Purpose::kTargetLoad) call.target_load = load;
      else if (!flow.boundaries.environment_transfer && AfterReply(read.instruction))
        call.conditional_target_load = load;
    }
    if (read.purpose == Purpose::kEntryTarget && read.value < 32 && call.target_register &&
        *call.target_register < 32 && CanForwardTarget(roles, *call.target_register, read.value)) {
      call.target_input = static_cast<std::uint8_t>(read.value);
      // A loop can revisit even the first transfer after resumption.
      call.input_requires_preservation = AfterReply(read.instruction);
    }
  }

  // Called only after all normal edges in the dense reading graph have
  // destinations. Landing entries have different roots and never borrow
  // these facts. Keep the solve local to this projection.
  void ObservePrefix(artifact::CallSummary& summary, const artifact::Function& fn, AddressModel model) {
    if (!summary.reading_control_available || summary.reading_environment_boundary ||
        flow.has_register_jumps || !flow.has_register_targets ||
        std::ranges::none_of(summary.calls, [](const auto& call) { return call.target_register.has_value(); }))
      return;
    const auto start = std::get<artifact::VirtualAddress>(fn.start).value;
    const auto facts = ProveRegisterReads(flow, roles, CallDomain{start, model == AddressModel::kFixed});
    auto next = facts.reads.begin();
    for (auto& call : summary.calls) {
      if (!call.target_register) continue;
      const auto site = call.offset / 4;
      while (next != facts.reads.end() && next->instruction <= site) {
        if (next->instruction == site) Observe(call, *next);
        ++next;
      }
    }
  }
};
}  // namespace

artifact::CallSummary CallIndex::DescribeCalls(std::size_t index, const Flow& flow,
                                               CallResolution resolution,
                                               artifact::RecoveryEvidence* prefix,
                                               std::size_t refused_offset,
                                               std::uint32_t guard_inputs,
                                               std::span<const RegisterFacts::Read> report_only) const {
  const auto& fn = functions_[index];
  const auto* start = std::get_if<artifact::VirtualAddress>(&fn.start);
  const auto* section = std::get_if<artifact::SectionOffset>(&fn.start);
  auto fixup = fn.calls.begin();
  std::span<const RegisterFacts::Read> partial;
  CallOrigins origins{flow, target_.roles};
  if (resolution == CallResolution::kPartial || resolution == CallResolution::kRangeOrigins)
    partial = flow.sealed_reads ? std::span<const RegisterFacts::Read>(flow.sealed_reads->reads)
                                : report_only;
  const bool located = model_ != AddressModel::kSections && start && fn.calls.empty() &&
                       fn.code.size() <= UINT64_MAX - start->value;
  artifact::CallSummary result;
  result.decoded = true;
  // The dense decoder stops at each BR. Before speculative discovery,
  // ordinary edges form a closed prefix ending immediately before each BR.
  const bool bounded = prefix && resolution == CallResolution::kProvisional &&
      flow.has_register_jumps && !flow.started_jump_expansion && located &&
      !fn.fragmented_instructions;
  bool has_body = false;
  // First check the entry-reachable normal projection. Exception routes
  // belong to the full contract, even when no landing pad is decoded.
  // Compaction keeps branch edges and original word indices. A leaf can
  // expose its register effects without projecting a call across a gap.
  const bool environment_transfer = flow.boundaries.environment_transfer;
  result.open_control = !located ||
      (fn.fragmented_instructions && (!flow.calls.empty() || environment_transfer)) ||
      (flow.has_register_jumps && resolution == CallResolution::kProvisional && !bounded) ||
      flow.has_authenticated_calls;
  result.has_return_site = flow.boundaries.return_site;
  result.calls.reserve(flow.calls.size());
  ir::EffectFootprint footprint;
  // A single opaque invocation can saturate every may-effect, including
  // interrupted accesses. Seed from the existing decoded site index so
  // even a late call avoids projecting the whole prefix. The physical
  // walk still validates control and records every ordered occurrence.
  if (!flow.calls.empty()) {
    const auto first = flow.calls.front();
    if (const auto call = ProjectCall(flow.graph[first], first))
      footprint.Include(call->effects);
  }
  const bool need_effects = !footprint.Saturated();
  for (std::size_t i = 0; i < flow.graph.size(); ++i) {
    const auto& point = flow.graph[i];
    if (!point.operation) continue;
    const auto& op = *point.operation;
    const auto view = ProjectCall(point, i);
    if (need_effects) footprint.Include(view ? view->effects : ProjectEffects(op));
    // The decoder's register-jump flag predates target convergence. Only
    // a settled transfer out of this function can use the tail protocol.
    // Local computed branches still need their own edge proof.
    if (bounded && op.op == Op::kBranch && op.register_target && !point.target_observed &&
        !op.AuthenticatesTarget() && op.left < 32 && op.left < target_.roles.size &&
        op.left != target_.roles.zero) {
      prefix->reading_jumps.push_back({i * 4, op.left});
    } else if (op.register_target && op.op != Op::kCall &&
               (op.op != Op::kTailCall || !point.target_observed || op.AuthenticatesTarget())) {
      result.open_control = true;
    }
    if (op.op != Op::kNop && op.op != Op::kBranch && op.op != Op::kRegionExit) has_body = true;
    if (op.TransformsLink()) {
      // The open backend must independently witness each stack-based
      // link request. Other modifiers need their own control protocol.
      result.open_control |= op.link_modifier != LinkModifier::kStack ||
          (op.op != Op::kPointerTransform && op.op != Op::kReturn);
    }
    if (op.op == Op::kReturn && op.left != target_.roles.link) {
      result.open_control |= !op.PlainReturn() || op.left >= target_.roles.size;
      result.reading_explicit_return = true;
    }
    if (!view) continue;
    artifact::ReadingCall call{view->site.origin, view->transfer == ir::CallTransfer::kTail};
    if (const auto reg = view->inputs.TargetRegister()) {
      if (*reg >= target_.roles.size || (*reg == target_.roles.zero && call.tail))
        result.open_control = true;
      // The zero operand determines the request value, not a mapped
      // entry or the outcome. Retain its physical register identity.
      call.target_register = *reg;
    }
    while (fixup != fn.calls.end() && fixup->offset < call.offset) ++fixup;
    call.image_relative = model_ == AddressModel::kRebased;
    if (fixup != fn.calls.end() && fixup->offset == call.offset) {
      call.relocation = &*fixup;
      if (!section || call.target_register || fixup->tail != call.tail) {
        // Keep the conflicting witness for ProjectBinding. An unpatched
        // displacement must never identify a neighbor or a recursive call.
        result.open_control = true;
        result.calls.push_back(call);
        continue;
      }
    }
    // Merge the existing ordered SSA reads into this walk. Strict binding
    // may have stopped before or after this site, independently of its value.
    const RegisterFacts::Read* settled = nullptr;
    if (call.target_register && !partial.empty()) {
      while (!partial.empty() && partial.front().instruction <= i) {
        const auto& read = partial.front();
        // Both partial binding and a missing sequential successor use
        // sealed reads from the original graph. The link PC in op.value
        // may already have replaced the register target.
        if (read.instruction == i &&
            read.purpose == RegisterFacts::Purpose::kCallTarget &&
            read.value % 4 == 0) settled = &read;
        if (read.instruction == i) origins.Observe(call, read);
        // A refusal at one transfer does not erase the SSA input identity
        // of another. These facts nominate guards only, never a binding.
        if (resolution == CallResolution::kPartial && prefix && located && !call.tail &&
            call.offset != refused_offset &&
            read.instruction == i && read.value < 32 && *call.target_register < 32 &&
            CanForwardTarget(target_.roles, *call.target_register, read.value)) {
          const bool frame = read.purpose == RegisterFacts::Purpose::kFrameCallbackInput;
          if (read.purpose == RegisterFacts::Purpose::kEntryTarget ||
              (frame && (guard_inputs & (1u << read.value))))
            prefix->additional_callbacks.push_back({call.offset,
                {static_cast<std::uint8_t>(*call.target_register), static_cast<std::uint8_t>(read.value)},
                frame});
        }
        partial = partial.subspan(1);
      }
    }
    const bool known_register = settled || (call.target_register && point.target_observed &&
                                             resolution == CallResolution::kAddresses);
    if (resolution == CallResolution::kBound || (!settled && known_register && point.target != SIZE_MAX)) {
      // Resolve has already checked the exact entry in this address domain.
      // op.value may now hold a link PC, not the original BLR operand.
      const auto& target = functions_[point.target];
      call.preemptible = target.preemptible;
      if (!target.preemptible) call.function = point.target;
      call.symbol = target.name;
      if (const auto* va = std::get_if<artifact::VirtualAddress>(&target.start))
        call.address = *va;
      else call.section_target = std::get<artifact::SectionOffset>(target.start);
    } else if (!call.target_register || known_register) {
      // Do not promote provisional SSA values when another predecessor
      // prevented target convergence. Direct transfers remain independent.
      const auto base = start ? start->value : section->offset;
      if (known_register) {
        const auto value = settled ? settled->value : op.value;
        if (section) call.section_target = artifact::SectionOffset{section->section, value};
        else call.address = artifact::VirtualAddress{value};
      } else if (call.relocation) call.section_target = call.relocation->target;
      else if (call.offset <= UINT64_MAX - base) {
        if (const auto destination = detail::RelativeTarget(base + call.offset, op.displacement)) {
          if (section) call.section_target = artifact::SectionOffset{section->section, *destination};
          else call.address = artifact::VirtualAddress{*destination};
        }
      }
      if (!call.address && !call.section_target) result.open_control = true;
      else if (settled && !settled->independent_target && origins.AfterReply(i)) {
        // The sealed solve assumes ABI preservation across returning calls.
        // Keep the value for inspection only, never as a resolved entry.
        call.requires_preservation = true;
      } else {
        DescribeFirstHop(call);
      }
    }
    result.calls.push_back(call);
  }
  result.open_control |= result.calls.size() != flow.calls.size() ||
                         (environment_transfer && flow.started_jump_expansion);
  result.reading_control_available = !result.open_control && (!prefix || has_body);
  if (bounded) {
    result.reading_control_available &= has_body && !prefix->reading_jumps.empty();
    if (!result.reading_control_available) prefix->reading_jumps.clear();
    result.open_control = true;
  }
  result.reading_omits_handlers = fn.exceptions && result.reading_control_available;
  result.reading_environment_boundary = environment_transfer && result.reading_control_available;
  result.open_control |= bool(fn.exceptions) || environment_transfer || fn.fragmented_instructions ||
                         result.reading_explicit_return;
  result.reads_memory = footprint.reads;
  result.writes_memory = footprint.writes;
  result.language_throw_possible = footprint.language_throw;
  result.machine_fault_possible = footprint.machine_fault;
  result.abrupt_possible = footprint.language_throw || footprint.machine_fault;
  result.read_before_abrupt = footprint.interrupted_read;
  result.write_before_abrupt = footprint.interrupted_write;
  return result;
}

// Only on a private, physically indexed reading graph. Reserve the first
// synthetic point for fallthrough before assigning any taken-only exits.
static std::optional<std::size_t> InstallReadingExits(
    Flow& flow, bool resume_outside, const ReadingLimits::Stops& stops) {
  std::optional<std::size_t> resume;
  if (resume_outside) {
    resume = flow.graph.size();
    flow.graph.emplace_back().operation.emplace(Op::kRegionExit);
  }
  for (const auto& stop : stops)
    if (stop.taken_displacement)
      detail::AppendTakenBoundary(flow, stop.offset / 4, stop);
  return resume;
}

CallIndex::ResumeRequirements CallIndex::RequiredResumeCalls(std::size_t index,
    const std::function<bool(const artifact::ReadingCall&)>& terminal,
    const std::function<bool(const artifact::ReadingCall&)>& local) const {
  if (index >= functions_.size() || model_ == AddressModel::kSections) return {};
  const auto& fn = functions_[index];
  const auto* start = std::get_if<artifact::VirtualAddress>(&fn.start);
  if (!start || !fn.refusal.empty() || !fn.calls.empty() ||
      fn.fragmented_instructions || fn.code.size() > UINT64_MAX - start->value)
    return {};
  // A bounded table can accompany a normal-only reading. Do not infer
  // propagation from a gap, a candidate layout or a missing landing.
  if (fn.exceptions && !fn.exceptions->verified && !fn.exceptions->candidate) return {};
  const CodeBase base = model_ == AddressModel::kFixed ? CodeBase{*start} : CodeBase{FunctionBase{index}};
  Flow flow;
  ReadingLimits::Stops stops;
  ReadingLimits limits(stops);
  // Only a fully traversed prefix can account for every possible bypass.
  const auto failure = DecodeFlow(fn.code, target_.decode, flow, base, {}, fn.embedded_data, &limits);
  if ((failure && !limits.verified) ||
      flow.boundaries.other_exit || flow.calls.empty()) return {};
  // Request the validated physical prefix before any register jump.
  // A readable prefix suffices for dominance, never for ABI binding.
  artifact::RecoveryEvidence prefix;
  auto summary = DescribeCalls(index, flow, CallResolution::kProvisional,
                               flow.has_register_jumps ? &prefix : nullptr);
  if (!summary.reading_control_available) return {};
  // Unknown continuations can escape normally. Join every reading
  // boundary with returns and tails, but never with faults or traps.
  InstallReadingExits(flow, limits.resume_outside, stops);
  struct NormalReplies {
    std::span<const Point> points;
    std::span<const std::uint8_t> stops{};

    std::size_t Size() const { return points.size() + 1; }
    // A transfer with unknown continuation can bypass every later call.
    // Stop at the first such transfer, even when sequential resumption
    // is possible. Never follow a register jump's placeholder target.
    bool Exits(std::uint32_t site) const {
      const auto& op = *points[site].operation;
      return op.op == Op::kReturn || op.op == Op::kTailCall || op.op == Op::kRegionExit ||
             op.EnvironmentTransfer() || (op.op == Op::kBranch && op.register_target);
    }
    bool Valid(std::uint32_t site) const {
      if (site == points.size() || !points[site].operation || Exits(site)) return true;
      bool valid = true;
      points[site].VisitNormalSuccessors(site, [&](unsigned, ir::FlowEdgeKind, std::size_t next) {
        valid &= next < points.size() && points[next].operation.has_value();
      });
      return valid;
    }
    std::size_t Count(std::uint32_t site) const {
      if (site == points.size() || !points[site].operation) return 0;
      if (!stops.empty() && stops[site]) return 0;
      if (Exits(site)) return 1;
      const auto path = points[site].NormalControl();
      return ir::HasTaken(path) + ir::HasNext(path);
    }
    ir::BlockId Target(std::uint32_t site, std::size_t ordinal) const {
      if (Exits(site)) return {static_cast<std::uint32_t>(points.size())};
      const auto& point = points[site];
      if (!ordinal && ir::HasTaken(point.NormalControl())) return {static_cast<std::uint32_t>(point.target)};
      return {site + 1};
    }
  };
  try {
    const auto dominance = graph::BuildDominanceIndex(NormalReplies{flow.graph},
                                                      ir::BlockId{}, graph::DominanceMode::kForward);
    const ir::BlockId exit{static_cast<std::uint32_t>(flow.graph.size())};
    if (!dominance.forward.nodes[exit.value].begin) return {};
    ResumeRequirements result;
    result.omits_handlers = summary.reading_omits_handlers;
    for (const auto& call : summary.calls) {
      if (call.target_register) continue;
      const ir::BlockId site{static_cast<std::uint32_t>(call.offset / 4)};
      if (dominance.forward.Dominates(site, exit)) {
        result.mandatory.push_back(call);
        if (terminal(call)) {
          result.alternatives.clear();
          return result;
        }
      } else if (dominance.forward.nodes[site.value].begin && terminal(call)) {
        result.alternatives.push_back(call);
      }
    }
    // Test the whole set once. Suppress continuations, including a tail's
    // synthetic exit edge, without modifying the physical graph.
    const auto covers = [&] {
      if (result.alternatives.size() < 2) return false;
      std::vector<std::uint8_t> cut(flow.graph.size());
      for (const auto& call : result.alternatives) cut[call.offset / 4] = 1;
      const auto remaining = graph::BuildDominanceIndex(NormalReplies{flow.graph, cut},
          ir::BlockId{}, graph::DominanceMode::kForward);
      if (!remaining.forward.nodes[exit.value].begin) {
        std::erase_if(result.alternatives, [&](const auto& call) {
          return !remaining.forward.nodes[call.offset / 4].begin;
        });
        return true;
      }
      return false;
    };
    if (!covers()) {
      // A second cut may depend on local suffixes. Keep the first
      // reachable sites in physical order, never a site after the cut.
      const auto direct = result.alternatives.size();
      result.alternatives.clear();
      for (const auto& call : summary.calls) {
        const ir::BlockId site{static_cast<std::uint32_t>(call.offset / 4)};
        if (!call.target_register && dominance.forward.nodes[site.value].begin &&
            !dominance.forward.Dominates(site, exit) && (terminal(call) || local(call)))
          result.alternatives.push_back(call);
      }
      const auto candidates = result.alternatives.size();
      if (candidates == direct || !covers()) {
        result.alternatives.clear();
      } else if (result.alternatives.size() < candidates) {
        // The first cut may include returning helpers. In the original
        // graph a postdominator is sufficient for every cut site in its
        // subtree. Represent that set once, even across a shared join.
        auto proof = graph::BuildPostdominators(NormalReplies{flow.graph});
        const auto* tree = std::get_if<graph::DominatorTree>(&proof);
        if (!tree) return result;
        const auto order = [&](const artifact::ReadingCall& call) {
          return tree->nodes[call.offset / 4].begin;
        };
        auto& cut = result.alternatives;
        std::ranges::sort(cut, {}, order);
        const auto rank = [&](std::uint32_t stamp) {
          return std::size_t(std::ranges::lower_bound(cut, stamp, {}, order) - cut.begin());
        };
        for (const auto& call : summary.calls) {
          const ir::BlockId site{static_cast<std::uint32_t>(call.offset / 4)};
          if (call.target_register || !dominance.forward.nodes[site.value].begin ||
              dominance.forward.Dominates(site, exit)) continue;
          const auto& node = tree->nodes[site.value];
          if (!node.begin) continue;
          const auto first = rank(node.begin);
          const auto end = rank(node.end);
          if (first == end || order(cut[first]) == node.begin) continue;
          if (terminal(call) || local(call))
            result.replacements.push_back({call, first, end});
        }
      }
    }
    return result;
  } catch (graph::DominatorError) {
    return {};
  }
}

static std::optional<Failure> DecodeFragmented(const artifact::Function& fn, const CodeBase& base,
                                               const Target& target, Flow& flow, bool physical_calls = false) {
  const auto* address = std::get_if<artifact::VirtualAddress>(&fn.start);
  if (!address || !fn.calls.empty() || !fn.embedded_data.empty())
    return Failure{0, "invalid_fragmented_range", Stage::kRange};
  detail::SparseFlow sparse;
  if (physical_calls) {
    // An indirect request reads the register at this point. Do not
    // speculate about its value or follow any register jump.
    sparse.graph.SetLimit(fn.code.size() / 4);
    if (auto failure = detail::ExtendFlow(fn.code, target.decode, sparse, base, 0, nullptr))
      return failure;
    if (sparse.has_register_jumps || sparse.has_authenticated_calls || !sparse.has_exit)
      return Failure{0, "incomplete_control", Stage::kControl};
  } else if (auto failure = detail::DecodeSparse(fn.code, address->value, base, target, sparse))
    return failure;
  if (sparse.instructions != fn.fragmented_instructions ||
      sparse.graph.extent() != sparse.graph.size())
    return Failure{0, "fragmented_range_mismatch", Stage::kControl};
  sparse.graph.Compact(flow, sparse.calls);
  flow.instructions = sparse.instructions;
  flow.leaders = sparse.leaders;
  flow.stack_indices = sparse.stack_indices;
  flow.link_modifiers = sparse.link_modifiers;
  flow.derives_stack = sparse.derives_stack;
  flow.address_bases = sparse.address_bases;
  flow.address_definitions = sparse.address_definitions;
  flow.pointer_loads = sparse.pointer_loads;
  flow.split_address_bases = sparse.split_address_bases;
  flow.address_writebacks = sparse.address_writebacks;
  flow.store_bases = sparse.store_bases;
  flow.indexed_store = sparse.indexed_store;
  flow.word_definitions = sparse.word_definitions;
  flow.boundaries = sparse.boundaries;
  flow.has_exit = true;
  return {};
}

std::optional<artifact::OpenTailLeaf> CallIndex::RecoverOpenLeaf(std::size_t index, const Target& target) const {
  auto leaf = RecoverOpenMachine(index, target, {}, {});
  if (!leaf) return {};
  return artifact::OpenTailLeaf{std::move(leaf->body), leaf->paths.supervisor_sites != 0,
                                leaf->paths, leaf->binding};
}

std::optional<CallIndex::MachineProjection> CallIndex::RecoverOpenMachine(
    std::size_t index, const Target& target,
    std::span<artifact::RecoveryEvidence::InstructionBoundary> cuts,
    std::span<const std::size_t> request_words, bool fallthrough) const {
  const bool rebased = model_ == AddressModel::kRebased;
  if ((!rebased && model_ != AddressModel::kFixed) || index >= functions_.size()) return {};
  const auto& fn = functions_[index];
  const auto* base = std::get_if<artifact::VirtualAddress>(&fn.start);
  if (!base || fn.exceptions || (!rebased && fn.fragmented_instructions) || !fn.refusal.empty() ||
      (!rebased && fn.preemptible) || !fn.calls.empty() || fn.code.size() > UINT64_MAX - base->value ||
      !OwnsEntry(index, {0, base->value})) return {};
  // The original solver's graph has already retired. Re-lift just the
  // demanded entry, without replaying ABI inference or solving callees.
  bool supervisor = false;
  // An explicit reply may resume outside the extent. Only the local
  // projection ends here. No termination fact enters the ABI solver.
  const Decoder bounded = [&](std::uint32_t word, std::size_t offset) {
    auto decoded = target.decode(word, offset);
    if (auto* op = std::get_if<Operation>(&decoded); op && op->op == Op::kSupervisorCall) {
      supervisor = true;
      if (fn.code.size() - offset == 4) op->op = Op::kRegionExit;
    }
    return decoded;
  };
  Flow flow;
  const auto code_base = FunctionCodeBase(fn, index, model_);
  const bool calls = !request_words.empty();
  if (calls && ((!fn.fragmented_instructions && !fallthrough) || !rebased)) return {};
  if (fallthrough) {
    // Re-establish the only missing edge independently. A call at the
    // last word requires a reply protocol, never a sequential handoff.
    if (!rebased || fn.fragmented_instructions || !cuts.empty()) return {};
    ReadingLimits::Stops observed;
    ReadingLimits limits{observed};
    if (!DecodeFlow(fn.code, target.decode, flow, code_base, {}, fn.embedded_data, &limits) ||
        !limits.verified || !limits.resume_outside || !observed.empty() ||
        flow.boundaries.environment_transfer || flow.graph.empty() || !flow.graph.back().operation ||
        flow.graph.back().operation->op == Op::kCall) return {};
    flow.graph.emplace_back().operation.emplace(Op::kRegionExit);
  } else if (!cuts.empty()) {
    if (!fn.fragmented_instructions || !rebased) return {};
    // Re-decode each reachable word. Only a matching disabled instruction
    // or operand may become a terminal point, never a gap or unknown word.
    std::size_t observed = 0;
    Target limited = target;
    limited.decode = [&](std::uint32_t word, std::size_t offset) -> Decoded {
      auto decoded = target.decode(word, offset);
      const auto* failure = std::get_if<Failure>(&decoded);
      if (!offset || !failure || !(failure->feature_disabled || failure->unmodeled_operand)) return decoded;
      const auto stop = std::ranges::lower_bound(cuts, offset, {}, &artifact::RecoveryEvidence::InstructionBoundary::offset);
      if (stop == cuts.end() || stop->offset != offset || stop->taken_displacement ||
          stop->reason != failure->reason) return decoded;
      stop->witnessed_offset = offset;
      ++observed;
      return Operation{Op::kRegionExit};
    };
    if (DecodeFragmented(fn, code_base, limited, flow, calls) || observed != cuts.size() ||
        flow.boundaries.environment_transfer) return {};
  } else if (fn.fragmented_instructions) {
    if (DecodeFragmented(fn, code_base, target, flow, calls) || flow.boundaries.environment_transfer) return {};
  } else if (DecodeFlow(fn.code, bounded, flow, code_base, {}, fn.embedded_data)) return {};
  if (flow.calls.size() != request_words.size() || flow.has_register_jumps || flow.has_authenticated_calls) return {};
  std::vector<artifact::ReadingCall> requests;
  std::size_t tails = 0;
  if (calls) {
    requests = DescribeCalls(index, flow, CallResolution::kProvisional).calls;
    if (requests.size() != request_words.size()) return {};
    for (std::size_t i = 0; i < requests.size(); ++i) {
      const auto& request = requests[i];
      if (request.offset != request_words[i] * 4 || request.function ||
          (!request.address && !request.target_register)) return {};
      tails += request.tail;
    }
  }
  auto layout = PlanControl(flow.graph, target.roles.link);
  layout.reading_calls = requests;
  layout.open_call_base = base->value;
  if (rebased) {
    layout.open_image_function = index;
    PlanOpenProgress(flow.graph, layout);
  }
  if (!VerifyOpenControl(flow.graph, layout, target.roles.link)) return {};
  OpenLowering proof{fn.code};
  proof.range_exit = fallthrough;
  proof.fragmented_instructions = fn.fragmented_instructions;
  proof.instruction_stops = !cuts.empty();
  proof.supervisor_events = supervisor;
  auto result = target.render({flow.graph, layout, flow.instructions, target.data_order,
                                nullptr, nullptr, &proof});
  auto* source = std::get_if<Source>(&result);
  const auto& paths = proof.paths;
  const bool covered = calls ? paths.Covers(requests.size()) && paths.tails == tails &&
                               paths.interaction_closed && !paths.unresolved_local_exits &&
                               paths.ordered_fault_steps == paths.memory_steps
      : fallthrough || !cuts.empty() ? paths.CoversStoppedPrefix()
      : rebased ? paths.CoversLoadedLeaf() : paths.CoversLeaf();
  if (!source || source->text.empty() || !proof.completions_verified || !covered ||
      paths.instruction_exits != cuts.size() || paths.register_exits || paths.taken_exits ||
      paths.fallthrough_exit != fallthrough || paths.range_bytes != (fallthrough ? fn.code.size() : 0) ||
      supervisor != (paths.supervisor_sites != 0)) return {};
  if (rebased) {
    const auto resume = !calls ? artifact::OpenResumeProof::kNoCalls :
        tails == requests.size() ? artifact::OpenResumeProof::kTailOnly : artifact::OpenResumeProof::kExplicitDestination;
    // This proves execution only after the host selected this physical
    // address. Even a preemptible entry says nothing about symbol binding.
    if (!proof.binding || !proof.binding->Valid() ||
        proof.binding->model != artifact::OpenImageBinding::Model::kRebased ||
        proof.binding->entry != base->value || proof.binding->bytes != fn.code.size() ||
        paths.reachable > proof.binding->bytes / proof.binding->stride ||
        paths.fragmented_instructions != fn.fragmented_instructions ||
        !proof.requests_verified || proof.resume != resume) return {};
  }
  return MachineProjection{std::move(source->text), paths, rebased ? proof.binding : std::nullopt,
                           std::move(requests)};
}

void CallIndex::VerifyOpenCaller(std::size_t index, artifact::RecoveryEvidence& strict) const {
  if (model_ != AddressModel::kRebased || index >= functions_.size() || !strict.verification.closed ||
      !strict.summary.decoded || strict.summary.calls.empty()) return;
  const auto& fn = functions_[index];
  if (fn.exceptions || fn.fragmented_instructions || !fn.calls.empty() || !fn.refusal.empty() ||
      !std::holds_alternative<artifact::VirtualAddress>(fn.start)) return;

  // A bound solve can prune continuations and replace register targets.
  // Reconstruct the physical graph without consulting any callee contract.
  Flow flow;
  if (DecodeFlow(fn.code, target_.decode, flow, FunctionCodeBase(fn, index, model_), {}, fn.embedded_data) ||
      flow.has_register_jumps || flow.has_authenticated_calls) return;
  artifact::RecoveryEvidence physical;
  physical.summary = DescribeCalls(index, flow, CallResolution::kProvisional);
  const auto& summary = physical.summary;
  if (!summary.reading_control_available || summary.reading_explicit_return ||
      summary.open_control != strict.summary.open_control ||
      summary.has_return_site != strict.summary.has_return_site ||
      summary.calls.size() != strict.summary.calls.size()) return;
  for (std::size_t i = 0; i < summary.calls.size(); ++i) {
    const auto& site = summary.calls[i];
    const auto& bound = strict.summary.calls[i];
    if (site.offset != bound.offset || site.tail != bound.tail || site.target_register != bound.target_register ||
        !bound.image_relative || bound.relocation || bound.section_target ||
        (!site.target_register && (!site.address || !bound.address || site.address->value != bound.address->value)))
      return;
  }
  physical.verification = strict.verification;
  ReadControl(index, flow, physical);
  const auto relation = physical.VisitCalls([](const auto&) {});
  if (!relation.modular || !relation.maximum_bias) return;
  strict.verification = std::move(physical.verification);
  strict.open_body = std::move(physical.open_body);
}

// Only the normal reading has arbitrary replies. ABI frame coordinates
// cannot be borrowed here, even for a call to a known local entry.
static void DescribeStackBases(const Flow& flow, artifact::CallSummary& summary) {
  if (summary.reading_environment_boundary ||
      (!std::ranges::any_of(summary.calls, [](const auto& call) {
         const auto& load = call.HistoricalTargetLoad();
         return load && load->stack;
       }) && !std::ranges::any_of(summary.target_base_loads, [](const auto& load) {
         return load.operand.stack;
       }))) return;
  enum class Anchor { kUnseen, kEntry, kReply, kLatestReply, kUnknown };
  struct Position {
    Anchor anchor = Anchor::kUnseen;
    std::size_t offset = 0;
    std::uint64_t delta = 0;
    bool operator==(const Position&) const = default;
    bool Merge(Position other) {
      if (anchor == Anchor::kUnknown || *this == other) return false;
      if (anchor == Anchor::kUnseen) {
        *this = other;
      } else if (anchor != Anchor::kEntry && other.anchor != Anchor::kEntry &&
                 other.anchor != Anchor::kUnknown && delta == other.delta) {
        if (anchor == Anchor::kLatestReply) return false;
        *this = {Anchor::kLatestReply, 0, delta};
      } else {
        *this = {Anchor::kUnknown};
      }
      return true;
    }
  };
  struct State {
    Position before;
    bool queued = false;
  };
  PhaseArena scratch;
  std::pmr::vector<State> states(flow.graph.size(), &scratch);
  std::pmr::vector<std::size_t> pending(&scratch);
  graph::PropagateValues(pending, [&](std::size_t site, Position next) {
    return site < states.size() && flow.graph[site].operation && states[site].before.Merge(next);
  }, [](auto, const auto& offer) {
    offer(0, Position{Anchor::kEntry});
  }, [&](std::size_t site, const auto& offer) {
    const auto& point = flow.graph[site];
    const auto& op = *point.operation;
    auto next = states[site].before;
    if (op.op == Op::kCall) {
      next = {Anchor::kReply, point.Word(site) * 4};
    } else if (op.AdjustsStack() || (op.memory.stack && op.memory.Writeback())) {
      // The load itself observes the old base. Its own pre-index or
      // post-index displacement belongs to the physical operand.
      const bool fixed = op.AdjustsStack()
          ? op.op == Op::kAdjustStack && op.bits == 64 && op.immediate && !op.StackRegisterOffset()
          : !op.memory.Indexed() && !op.memory.Authenticated();
      if (fixed) next.delta += static_cast<std::uint64_t>(op.displacement);
      else next = {Anchor::kUnknown};
    }
    point.VisitNormalSuccessors(site, [&](unsigned, ir::FlowEdgeKind, std::size_t target) {
      offer(target, next);
    });
  }, [&](std::size_t site) -> bool& { return states[site].queued; });

  using Source = artifact::ReadingCall::BaseSource;
  const auto describe = [&](const artifact::TargetLoadOperand& load, std::optional<Source>& output) {
    const auto site = load.offset / 4;
    if (output || !load.stack || load.offset % 4 || site >= states.size() ||
        flow.graph[site].Word(site) != site) return;
    const auto& position = states[site].before;
    using enum Source::Kind;
    switch (position.anchor) {
      case Anchor::kUnseen:
      case Anchor::kUnknown: return;
      case Anchor::kEntry:
        if (site) output = Source{0, kStackPointer, 0, 0, position.delta};
        return;
      case Anchor::kReply:
        output = Source{position.offset, kResponseStackPointer, 0, 0, position.delta};
        return;
      case Anchor::kLatestReply:
        output = Source{0, kLatestResponseStackPointer, 0, 0, position.delta};
        return;
    }
  };
  for (auto& call : summary.calls)
    if (const auto& load = call.HistoricalTargetLoad()) describe(*load, call.target_base_source);
  for (auto& load : summary.target_base_loads) describe(load.operand, load.base_source);
}

void CallIndex::ReadControl(std::size_t index, Flow& flow,
                            artifact::RecoveryEvidence& evidence,
                            std::optional<std::size_t> resume_point) const {
  const auto& summary = evidence.summary;
  if (!evidence.reading_window && (!summary.decoded || !summary.reading_control_available)) return;
  // A leaf can still describe the return transfer even when its caller
  // cannot assume register preservation. Never manufacture a call event.
  if (!evidence.reading_window && summary.calls.empty() && !summary.has_return_site &&
      !summary.reading_no_local_exit &&
      evidence.reading_jumps.empty() &&
      evidence.reading_stops.empty() && !summary.incomplete_continuation) return;
  // The strict failure and physical summary have been finalized. Consume
  // the rejected root in place; no new reachability or target is inferred.
  for (const auto& stop : evidence.reading_jumps) {
    auto& exit = flow.graph[stop.offset / 4].operation.emplace(Op::kRegionExit);
    exit.register_target = true;
    exit.left = stop.target_register;
  }
  if (!evidence.reading_jumps.empty()) {
    // DescribeCalls admitted only a complete cut before every unresolved
    // jump, with no speculative successor. The consumed graph now ends at
    // state-observing stops. This does not close the physical call summary.
    flow.has_register_jumps = false;
    flow.has_exit = true;
    flow.sealed_reads.reset();
    CallOrigins{flow, target_.roles}.ObservePrefix(evidence.summary, functions_[index], model_);
  }
  if (summary.calls.empty() && !evidence.reading_jumps.empty() &&
      evidence.reading_stops.empty() && !summary.incomplete_continuation) {
    // No intervening call or followed register edge: replacing the stops
    // cannot change the entry domain. Only this projection owns the graph.
    std::vector<artifact::EntryStop> stops;
    stops.reserve(evidence.reading_jumps.size());
    std::uint32_t targets = 0;
    for (const auto& stop : evidence.reading_jumps) {
      targets |= std::uint32_t{1} << stop.target_register;
      stops.push_back({stop.offset, artifact::EntryStop::Kind::kJump,
                       artifact::RegisterDestination{stop.target_register, false}});
    }
    flow.has_register_targets = false;
    evidence.prepared_entry = SolveEntry(flow, std::move(stops), targets);
  }
  auto layout = PlanControl(flow.graph, target_.roles.link);
  layout.reading_calls = summary.calls;
  // Share the structural plan, but expose all machine writes to the
  // environment before introducing reading-only local substitutions.
  const bool rebased = model_ == AddressModel::kRebased;
  // A complete normal projection can witness the prefix before unwind.
  // Never add speculative landing edges to the entry-state analysis.
  const bool services = summary.reading_environment_boundary;
  const bool prefix = summary.reading_omits_handlers;
  const bool range = summary.incomplete_continuation;
  const bool jumps = !evidence.reading_jumps.empty();
  const bool ends_call = range && !summary.calls.empty() && !summary.calls.back().tail &&
      functions_[index].code.size() >= 4 && summary.calls.back().offset == functions_[index].code.size() - 4;
  const bool ends_service = range && services && resume_point && *resume_point &&
      *resume_point < flow.graph.size() && flow.graph[*resume_point - 1].operation &&
      flow.graph[*resume_point - 1].operation->op == Op::kSupervisorCall;
  const auto taken = std::size_t(std::ranges::count_if(evidence.reading_stops,
      [](const auto& stop) { return stop.taken_displacement.has_value(); }));
  const bool stops = !evidence.reading_stops.empty() &&
      std::ranges::all_of(evidence.reading_stops, [&](const auto& stop) {
        const auto id = stop.offset / 4;
        if (stop.offset % 4 || id >= functions_[index].code.size() / 4 ||
            id >= flow.graph.size() || !flow.graph[id].operation) return false;
        const auto& op = *flow.graph[id].operation;
        if (stop.taken_displacement)
          return Branch(op.op) && ir::HasNext(LocalPath(op.op)) && op.displacement == *stop.taken_displacement;
        return stop.offset && op.op == Op::kRegionExit && !op.register_target && !op.immediate;
      });
  const bool cycle = summary.open_control && summary.reading_no_local_exit;
  const bool state = cycle || summary.reading_explicit_return;
  // A resumed call can reach a later ordinary instruction at the range
  // boundary. Its sequential handoff is verified separately from a reply.
  const bool restricted = (stops || (range ? !summary.calls.empty() || ends_service : services || prefix || jumps || state)) &&
      !evidence.reading_window && (evidence.reading_stops.empty() || stops) &&
      !flow.has_register_jumps;
  const auto fragmented = functions_[index].fragmented_instructions;
  const bool leaf = !state && summary.calls.empty() && !jumps && !range && summary.has_return_site &&
      !summary.reading_no_local_exit && !evidence.reading_window && evidence.reading_stops.empty() &&
      (!fragmented || (!services && !prefix));
  if ((evidence.reading_stops.empty() || stops) &&
      (!summary.calls.empty() || (jumps && !range) || stops || leaf || state) &&
      (!summary.open_control || (leaf && fragmented) || restricted) &&
      (model_ == AddressModel::kFixed || rebased) && (!fragmented || leaf)) {
    if (rebased) layout.open_image_function = index;
    layout.open_call_base = std::get<artifact::VirtualAddress>(functions_[index].start).value;
    PlanOpenProgress(flow.graph, layout);
    OpenLowering open{functions_[index].code};
    open.supervisor_events = services;
    open.range_exit = range;
    open.fragmented_instructions = fragmented;
    open.instruction_stops = stops;
    open.no_local_exit = cycle;
    open.taken_exits = taken;
    auto adapter = target_.render({flow.graph, layout, flow.instructions, target_.data_order,
                                   nullptr, nullptr, &open});
    const bool control_verified = std::holds_alternative<Source>(adapter) &&
        VerifyOpenControl(flow.graph, layout, target_.roles.link);
    if (auto* source = std::get_if<Source>(&adapter);
        source && ((!restricted && !leaf) || (control_verified && services == (open.paths.supervisor_sites != 0) &&
            range == (open.paths.range_bytes != 0) &&
            open.paths.fragmented_instructions == fragmented &&
            open.paths.register_exits == evidence.reading_jumps.size() &&
            open.paths.no_local_exit == cycle &&
            bool(open.paths.explicit_returns) == summary.reading_explicit_return &&
            open.paths.taken_exits == taken && open.paths.instruction_exits == evidence.reading_stops.size() - taken &&
            open.paths.fallthrough_exit == (range && !ends_call && !ends_service) &&
            ends_service == open.paths.terminal_supervisor &&
            (leaf ? open.paths.CoversReturningLeaf() : open.paths.interaction_closed) &&
            open.requests_verified && open.completions_verified &&
            open.resume != artifact::OpenResumeProof::kUnverified))) {
      // An unresolved register target can stop recovery before Resolve
      // checks the caller. Local path evidence alone cannot bind an entry.
      evidence.verification.unique_open_entry = OwnsEntry(index, {0, *layout.open_call_base});
      if (open.binding && open.binding->entry == *layout.open_call_base &&
          (open.binding->model == artifact::OpenImageBinding::Model::kRebased) == rebased &&
          open.binding->bytes == functions_[index].code.size())
        evidence.verification.open_binding = open.binding;
      evidence.verification.open_control_verified = control_verified;
      evidence.verification.open_requests_verified = open.requests_verified;
      evidence.verification.open_image_relative = rebased;
      if (open.requests_verified && evidence.verification.open_control_verified) {
        evidence.verification.open_entry = open.entry;
        evidence.verification.open_paths = open.paths;
        evidence.verification.open_completions_verified =
            open.completions_verified && !range && !jumps && !stops && !state && !functions_[index].exceptions;
        for (auto& stop : evidence.reading_stops) {
          const auto site = stop.offset / 4;
          stop.witnessed_offset = flow.graph[site].Word(site) * 4;
          if (stop.taken_displacement) stop.witnessed_displacement = flow.graph[site].operation->displacement;
        }
        for (auto& jump : evidence.reading_jumps) {
          const auto site = jump.offset / 4;
          const auto& point = flow.graph[site];
          jump.witnessed_offset = point.Word(site) * 4;
          jump.witnessed_register = point.operation->left;
        }
        evidence.verification.open_unwind_prefix = prefix && open.completions_verified;
        evidence.verification.open_resume = open.resume;
      }
      evidence.open_body = std::move(source->text);
    }
    layout.open_call_base.reset();
    layout.open_image_function.reset();
  }
  // Strict callers retain their own source and ABI summary.
  if (evidence.verification.closed) return;
  // No call signatures or preserved registers are assumed. A nonempty
  // call set and empty summaries select state regions in the shared SSA
  // planner. Each opaque call observes the old state and kills all names.
  // The ABI suggests a register to observe after a normal response.
  // Its contents are unconstrained, including when the callee returns void.
  ReadingOrigins origins{evidence.reading_inputs, evidence.reading_positions,
                         std::get<artifact::VirtualAddress>(functions_[index].start).value, functions_};
  origins.image_relative = model_ == AddressModel::kRebased;
  if (evidence.prepared_entry) origins.entry_stops = evidence.prepared_entry->stops;
  layout.reading_origins = &origins;
  layout.reading_register = reading_.result;
  // The ABI solve may preserve stack and nonvolatile register names across
  // environment transfers. This projection has no such contract. Keep the
  // physical reads and writes, including flags and frame accesses, in order.
  if (!summary.reading_environment_boundary && !summary.reading_explicit_return &&
      !(summary.reading_no_local_exit && summary.open_control) &&
      !(evidence.reading_window && evidence.reading_window->environment_boundary))
    detail::PlanReadingValues(flow, target_.roles, reading_, layout);
  // Keep the executable stop projection separate. A computed prefix can
  // additionally expose local definitions, even when every jump stays
  // unresolved. Avoid duplicating a plain state-only entry.
  // Named fields have their own declarations. Adjusted bases still
  // carry entry evidence when an overlap withdraws the record layout.
  const bool entry_layout = !origins.records.empty() || !origins.entry_deltas.empty() ||
      std::ranges::any_of(origins.fixed_accesses, &artifact::ReadingAccess::NamedField) ||
      !origins.entry_arrays.empty();
  if (evidence.prepared_entry && !entry_layout &&
      std::ranges::none_of(layout.scalars.bindings, [](const auto& binding) {
        return binding.destination && !binding.dead && !binding.discard_result &&
               (binding.local || binding.initialize || binding.declares_mutable);
      })) {
    // A call-free executable prefix still owns its physical BR witnesses
    // even when the entry fragment already supplies the whole reading.
    if (evidence.open_body.empty()) evidence.reading_jumps.clear();
    return;
  }
  // A taken edge may target the same PC without being a call response.
  artifact::EntryRegion::StopStatement resume_stop;
  // Earlier environment replies retain unconstrained state. Only the
  // final ordinary call owns this sequential continuation marker.
  if (!ends_call || evidence.reading_window || (services && summary.calls.back().target_register))
    resume_point.reset();
  auto rendered = target_.render({flow.graph, layout, flow.instructions, target_.data_order,
                                  nullptr, nullptr, nullptr, resume_point ? &resume_stop : nullptr,
                                  nullptr, resume_point});
  if (auto* source = std::get_if<Source>(&rendered)) {
    evidence.resume_stop = resume_stop;
    evidence.reading = std::move(source->text);
    for (auto& [call, source, root, retained] : origins.target_bases) {
      evidence.summary.calls[call].target_base_source = source;
      evidence.summary.calls[call].target_root = root;
      evidence.summary.calls[call].retained_base_loads = std::move(retained);
    }
    evidence.summary.target_base_selections = std::move(origins.base_selections);
    ProveSelectionFlags(flow, target_.roles, evidence.summary.target_base_selections);
    for (auto& load : origins.base_load_sites)
      evidence.summary.target_base_loads.push_back({TargetOperand(flow.graph[load.site], load.site, target_.roles,
                                                                 load.part),
                                                    load.source, std::move(load.pointee), std::move(load.accesses),
                                                    !load.address});
    if (!fragmented && !evidence.reading_window) DescribeStackBases(flow, evidence.summary);
    evidence.reading_addresses = {origins.entry_bases, std::move(origins.records),
                                  std::move(origins.fixed_accesses), origins.EntryStrides()};
    evidence.reading_stack_writes = std::move(origins.stack_writes);
    const auto& fn = functions_[index];
    if (!evidence.reading.empty() && summary.reading_omits_handlers &&
        fn.exceptions && !evidence.reading_window) {
      evidence.candidate_handlers = detail::ReadLandings(
          fn, index, model_, functions_, target_, flow, summary, reading_, [&](const Flow& landing) {
            return DescribeCalls(index, landing, CallResolution::kProvisional);
          });
    }
  } else {
    evidence.reading_inputs.clear();
    evidence.reading_positions.clear();
    if (evidence.open_body.empty()) evidence.reading_jumps.clear();
    evidence.reading_stops.clear();
  }
}

Result CallIndex::Recover(std::size_t index, std::vector<artifact::FunctionArgument>* arguments,
                          std::uint32_t inputs, std::span<const artifact::DataWindow> windows,
                          artifact::RecoveryEvidence* evidence, std::vector<std::size_t>* bound_targets) const {
  if (evidence) *evidence = {};
  auto result = RecoverRoot(index, nullptr, arguments, inputs, windows, evidence, bound_targets);
  if (evidence) {
    if (auto* refusal = std::get_if<Failure>(&result)) {
      evidence->verification.refusal = *refusal;
      if (refusal->stage == Stage::kRange && index < functions_.size() &&
          !functions_[index].refusal.empty()) ReadWindow(index, *evidence);
    } else evidence->verification.closed = true;
  }
  return result;
}

static std::optional<artifact::CheckedSource> FinishChecked(
    Result&& result, detail::CheckedReturns& checked, unsigned link) {
  auto* source = std::get_if<Source>(&result);
  if (!source || !checked.registers || source->scalar.result_bits || source->extra_outputs ||
      (!checked.dependencies.empty() && source->stateful.result_bits) ||
      source->store_bits || source->load_result) return {};
  checked.registers.general |= std::uint32_t{1} << link;
  artifact::CheckedSource body{std::move(*source), checked.registers.general, std::move(checked.writes),
                               std::move(checked.dependencies), checked.registers.vector_low64};
  body.checks_closed_tail = checked.checks_closed_tail;
  body.call_frame_checks = std::move(checked.call_frames);
  return body;
}

std::optional<artifact::CheckedSource> CallIndex::RecoverChecked(
    std::size_t index, std::span<const std::size_t> available, std::optional<Failure>* refusal,
    std::vector<std::size_t>* bound_targets) const {
  if (refusal) refusal->reset();
  if (index >= functions_.size() || functions_[index].exceptions || target_.roles.link >= 32) {
    if (bound_targets) bound_targets->clear();
    return {};
  }
  detail::CheckedReturns checked;
  checked.available = available;
  // The caller may reuse the input vector as output storage. Publish only
  // after the last use of the available-adapter span and final validation.
  std::vector<std::size_t> targets;
  auto result = RecoverRoot(index, &checked, nullptr, 0, {}, nullptr, bound_targets ? &targets : nullptr);
  if (const auto* failure = std::get_if<Failure>(&result)) {
    if (refusal) *refusal = *failure;
    if (bound_targets) bound_targets->clear();
    return {};
  }
  auto source = FinishChecked(std::move(result), checked, target_.roles.link);
  if (bound_targets) {
    if (source) *bound_targets = std::move(targets);
    else bound_targets->clear();
  }
  return source;
}

static bool DecodeIndependentLeaf(const artifact::Function& fn, const CodeBase& base,
                                  const Target& target, Flow& flow) {
  if (!fn.refusal.empty() || fn.exceptions || !fn.calls.empty() || !fn.embedded_data.empty()) return false;
  if (fn.fragmented_instructions) {
    if (DecodeFragmented(fn, base, target, flow)) return false;
    // Compaction preserves operations, but not the dense register target flags.
    for (const auto& point : flow.graph)
      if (point.operation && point.operation->register_target) return false;
  } else if (DecodeFlow(fn.code, target.decode, flow, base)) return false;
  return !flow.has_register_jumps && flow.calls.empty();
}

std::optional<artifact::Source> CallIndex::RecoverIndependentLeaf(std::size_t index, const Target& target) const {
  if (index >= functions_.size()) return {};
  const auto& fn = functions_[index];
  Flow flow;
  if (!DecodeIndependentLeaf(fn, FunctionCodeBase(fn, index, model_), target, flow)) return {};
  detail::CallEffects effects;
  auto result = solve_(flow, target, effects);
  if (auto* source = std::get_if<artifact::Source>(&result)) return std::move(*source);
  return {};
}

std::optional<artifact::CheckedSource> CallIndex::RecoverCheckedLeaf(std::size_t index) const {
  if (index >= functions_.size() || target_.roles.link >= 32) return {};
  const auto& fn = functions_[index];
  Flow flow;
  if (!DecodeIndependentLeaf(fn, FunctionCodeBase(fn, index, model_), target_, flow) ||
      !flow.has_exit || flow.has_register_targets) return {};
  for (const auto& point : flow.graph)
    if (point.operation && (point.operation->register_target ||
                            !SupportsCheckedReturn(*point.operation, false))) return {};
  detail::CheckedReturns checked;
  detail::CallEffects effects;
  effects.checked = &checked;
  effects.return_checks = &checked.registers;
  auto result = solve_(flow, target_, effects);
  if (!effects.has_return_path || !checked.dependencies.empty()) return {};
  return FinishChecked(std::move(result), checked, target_.roles.link);
}

static std::optional<std::uint64_t> InitialPointer(
    std::span<const artifact::DataWindow> windows, std::uint64_t slot, artifact::ByteOrder order) {
  const auto next = std::ranges::upper_bound(windows, slot, {}, &artifact::DataWindow::address);
  if (next == windows.begin() || slot % 8) return {};
  const auto& window = *std::prev(next);
  const auto offset = slot - window.address;
  if (offset > window.bytes.size() || window.bytes.size() - offset < 8) return {};
  std::uint64_t value = 0;
  for (unsigned i = 0; i < 8; ++i)
    value = (value << 8) | window.bytes[offset + (order == artifact::ByteOrder::kBig ? i : 7 - i)];
  return value;
}

std::vector<std::size_t> CallIndex::InitialFunctionTable(const artifact::DataWindow& object) const {
  if (model_ != AddressModel::kFixed || object.address % 8 || object.bytes.size() % 8 ||
      object.bytes.size() > UINT64_MAX - object.address) return {};
  std::vector<std::size_t> targets;
  for (std::size_t offset = 0; offset < object.bytes.size(); offset += 8) {
    const auto value = InitialPointer({&object, 1}, object.address + offset, target_.data_order);
    if (!value) return {};
    const auto* candidate = FindAddress({0, *value});
    if (!candidate || functions_[candidate->index].preemptible ||
        !functions_[candidate->index].refusal.empty() || functions_[candidate->index].code.empty())
      return {};
    targets.push_back(candidate->index);
  }
  return targets;
}

Result CallIndex::RecoverRoot(std::size_t index, detail::CheckedReturns* checked,
                              std::vector<artifact::FunctionArgument>* arguments, std::uint32_t inputs,
                              std::span<const artifact::DataWindow> windows,
                              artifact::RecoveryEvidence* evidence, std::vector<std::size_t>* bound_targets) const {
  if (bound_targets) bound_targets->clear();
  if (index >= functions_.size())
    return Failure{0, "invalid_function", Stage::kRange};
  // Iterative Tarjan traversal. Completed children of an open component
  // retain their graph until its root closes. Ordinary leaves stay local.
  CallFrame root{index};
  // An address discovered through a preserved register may outlive the
  // callee proof. Select its reporting scope only after the component closes.
  // A target-only projection cannot answer later ABI queries. When it
  // was not reusable for analysis, expose its reads only after rejection.
  std::vector<RegisterFacts::Read> report_only;
  const auto rejected_summary = [&] {
    const auto scope = root.flow.sealed_reads || !report_only.empty()
        ? CallResolution::kPartial : CallResolution::kAddresses;
    auto summary = DescribeCalls(index, root.flow, scope, nullptr, SIZE_MAX, 0, report_only);
    // ExitProof::kAfterCallBinding can defer the exit check. An ordinary
    // call still has a local normal successor even if its binding failed.
    summary.reading_no_local_exit = summary.reading_control_available && !root.pending_resume &&
        !root.terminal_calls && !root.flow.has_exit && !root.flow.has_register_jumps;
    return summary;
  };
  auto* return_checks = checked ? &checked->registers : nullptr;
  root.effects.checked = checked;
  root.effects.return_checks = return_checks;
  std::vector<CallFrame> frames;
  ActiveCalls active;
  auto at = [&](std::size_t slot) -> CallFrame& {
    return slot ? frames[slot - 1] : root;
  };
  const auto may_prune = [&](const CallFrame& frame) {
    const auto& flow = frame.flow;
    const auto& fn = functions_[frame.id];
    return !return_checks && !fn.exceptions && !fn.fragmented_instructions &&
           !flow.has_register_jumps && !flow.has_authenticated_calls &&
           (!flow.has_register_targets || model_ != AddressModel::kSections) &&
           !flow.boundaries.environment_transfer && !flow.boundaries.other_exit;
  };
  // Only a rejected reading owns a synthetic continuation boundary.
  std::optional<std::size_t> resume_point;
  const auto expose_prefix = [&](bool resume_outside) {
    auto& summary = evidence->summary;
    // A missing normal reply cannot change any earlier operand. Reuse
    // the sealed reads only on the original graph, before appending exits.
    // Other cuts may have unexamined predecessors and stay provisional.
    const auto scope = root.pending_resume ? CallResolution::kRangeOrigins : CallResolution::kProvisional;
    summary = DescribeCalls(index, root.flow, scope, evidence, SIZE_MAX, 0, report_only);
    summary.incomplete_continuation = resume_outside && summary.reading_control_available;
    summary.open_control = true;
    if (!summary.reading_control_available) evidence->reading_stops.clear();
    std::ranges::sort(evidence->reading_stops, {}, &artifact::RecoveryEvidence::InstructionBoundary::offset);
    resume_point = InstallReadingExits(root.flow, summary.incomplete_continuation, evidence->reading_stops);
    // The pending-resume path already consumed its sealed reads. Opaque
    // jumps must wait for ReadControl to install the last stop edges.
    if (!root.pending_resume && evidence->reading_jumps.empty())
      CallOrigins{root.flow, target_.roles}.ObservePrefix(summary, functions_[index], model_);
  };
  auto enter = [&](CallFrame& frame) -> std::optional<Failure> {
    const auto id = frame.id;
    auto& fn = functions_[id];
    if (!fn.refusal.empty()) return Failure{0, fn.refusal, Stage::kRange};
    const auto base = FunctionCodeBase(fn, id, model_);
    // A landing can address the frame via the preserved frame pointer
    // even when the canonical frame address uses SP. Select these reads
    // before indirect-call observations are sealed.
    if (fn.exceptions && fn.exceptions->verified)
      frame.flow.unwind_frame =
          std::any_of(fn.exceptions->frames.begin(),
                      fn.exceptions->frames.end(),
                      [&](const auto& row) {
                        return row.base == target_.roles.frame;
                      }) ||
          std::any_of(fn.exceptions->routes.begin(),
                      fn.exceptions->routes.end(),
                      [](const auto& route) { return route.target != 0; });
    if (fn.fragmented_instructions) {
      if (auto failure = DecodeFragmented(fn, base, target_, frame.flow)) return failure;
    } else {
      const bool observing = evidence && &frame == &root;
      std::optional<ReadingLimits> limits;
      if (fn.calls.empty() && model_ != AddressModel::kSections) {
        if (observing) limits.emplace(evidence->reading_stops);
        else if (!fn.exceptions && !return_checks) limits.emplace().defer_fallthrough = true;
      }
      if (auto failure = DecodeFlow(fn.code, target_.decode, frame.flow, base,
                                    fn.calls, fn.embedded_data, limits ? &*limits : nullptr,
                                    !fn.exceptions && !frame.effects.return_checks
                                        ? ExitProof::kAfterCallBinding : ExitProof::kLocal)) {
        if (!limits || !limits->verified) return failure;
        if (!limits->first) {
          // A complete physical graph with no exit and no cut. Keep its
          // normal edges separate from any ABI or termination proof.
          if (observing) {
            expose_prefix(false);
            evidence->summary.reading_no_local_exit = evidence->summary.reading_control_available;
          }
          return failure;
        }
        // A single missing sequential successor cannot feed any earlier
        // operand. An ordinary call may close that edge directly or cut
        // every path to its source. No other missing edge is admissible.
        if (!limits->resume_outside || (limits->stops && !limits->stops->empty()) ||
            !may_prune(frame) || !std::ranges::any_of(frame.flow.calls, [&](auto site) {
              return frame.flow.graph[site].operation->op == Op::kCall;
            })) {
          if (observing) expose_prefix(limits->resume_outside);
          return failure;
        }
        frame.pending_resume = true;
      }
      if (frame.flow.has_register_targets) {
        const auto start = AddressCoordinates(fn.start).second;
        if (std::holds_alternative<std::monostate>(base) ||
            fn.code.size() > UINT64_MAX - start)
          return Failure{0, "unverified_call_address", Stage::kControl};
        const bool sealed = !frame.flow.has_register_jumps && !frame.flow.has_authenticated_calls;
        // Preserve observations at a range end without nominating a
        // callback adapter for a function lacking a local continuation.
        const auto guard_inputs = !frame.pending_resume && !fn.exceptions && !fn.fragmented_instructions ? inputs : 0;
        const auto failure = sealed
            ? ResolveSealedCalls(frame.flow, target_,
                                 {start, std::holds_alternative<artifact::VirtualAddress>(base)},
                                 observing ? evidence : nullptr,
                                 guard_inputs, may_prune(frame) ? &frame.deferred_register : nullptr, report_only,
                                 frame.effects.checked != nullptr)
            : detail::ProveRegisterTargets(frame.flow, start, base, fn.code, target_);
        if (failure) {
          if (frame.pending_resume) return frame.MissingResume();
          if (observing)
            evidence->summary = DescribeCalls(id, frame.flow, sealed ? CallResolution::kPartial
                                                                     : CallResolution::kProvisional,
                                               evidence, failure->offset, guard_inputs, report_only);
          return failure;
        }
      }
    }
    const auto resolution = Resolve(id, frame.flow, false,
                                    may_prune(frame) ? &frame.first_unbound : nullptr);
    if (resolution) {
      if (frame.pending_resume) return frame.MissingResume();
      if (frame.deferred_register != SIZE_MAX) {
        const auto site = frame.deferred_register;
        const auto& reads = *frame.flow.sealed_reads;
        auto* observation = &frame == &root ? evidence : nullptr;
        const auto failure = UnboundRegisterTarget(frame.flow.graph[site], site, reads,
            reads.Find(site, RegisterFacts::Purpose::kCallTarget), observation, inputs);
        if (observation)
          observation->summary = DescribeCalls(id, frame.flow, CallResolution::kPartial,
                                                observation, failure.offset, inputs);
        return failure;
      }
      if (evidence && &frame == &root && !fn.fragmented_instructions)
        evidence->summary = rejected_summary();
      return resolution;
    }
    if (frame.effects.return_checks) {
      // Only the root may use checked callees. The normal continuation
      // of such an edge requires a successful run-time return check.
      // Keep complete state for pre-call and exit checks even when
      // all calls bind to strict implementations.
      const bool supervisor = frame.flow.boundaries.environment_transfer &&
          !frame.flow.calls.empty() && !frame.flow.has_register_targets &&
          !fn.fragmented_instructions && !fn.exceptions &&
          SupportsSupervisorResumption(frame.flow, checked);
      if (supervisor) frame.effects.entry_region = true;
      for (const auto& point : frame.flow.graph) {
        if (!point.operation) continue;
        const auto& op = *point.operation;
        if (supervisor && op.op == Op::kSupervisorCall) continue;
        // Sealed SSA and exact image binding prove the destination only.
        // The edge walk independently requires either a checked adapter or
        // a closed call contract, including for mixed direct/indirect calls.
        if (!SupportsCheckedReturn(op, !checked->available.empty() || op.PlainDirectCall()))
          return Failure{0, "unsupported_checked_control", Stage::kControl};
        // A register jump becomes a tail only after target propagation
        // validates all incoming paths and Resolve binds the image entry.
        const bool resolved_tail = model_ == AddressModel::kFixed &&
            op.op == Op::kTailCall && point.target_observed &&
            point.target != SIZE_MAX && !op.symbolic_pc && !frame.flow.has_authenticated_calls;
        if (op.register_target && (model_ == AddressModel::kSections ||
            (!resolved_tail && !frame.flow.BoundRegisterCall(point))))
          return Failure{0, "unsupported_checked_control", Stage::kControl};
      }
    }
    frame.low = frames.size();
    if (!frame.flow.calls.empty()) active.emplace(id, frame.low);
    return {};
  };
  struct Proof {
    Published abi;
    const ProofDirectory::Record* record = nullptr;
    void Attach(detail::CallEffects& effects, std::size_t site) const {
      // Include tail edges and opaque targets even if they add no callable
      // signature. A missing component proof must also block our callers.
      std::uint32_t writes = UINT32_MAX;
      if (abi.TracksPreservedWrites()) {
        if (record) writes = record->preserved_writes;
        else if (abi.state & Published::untouched_saved) writes = 0;
      }
      effects.callee_preserved_writes |= writes;
      const auto before = effects.state_calls.size();
      const auto scalars = effects.scalar_calls.size();
      abi.Attach(effects, site);
      // Only a closed callee may contribute this fact. A deferred edge in
      // an active component has no attached call, even on a warm traversal.
      const bool preserves = abi.Status() == Summary::kPrivate ||
                             abi.Status() == Summary::kPrivateNoAbrupt;
      if (preserves) ++effects.private_calls;
      const auto* integers = record && record->integers ? &*record->integers : nullptr;
      if (effects.scalar_calls.size() != scalars) {
        auto& call = effects.scalar_calls.back();
        call.preserves_caller_frame = preserves;
        call.integers = integers;
      }
      if (effects.state_calls.size() != before) {
        auto& call = effects.state_calls.back();
        call.preserves_caller_frame = preserves;
        call.preserved_writes = writes;
        if (!record) return;
        call.integers = integers;
        call.parameter_layouts = record->parameters;
        call.element_layouts = record->elements;
        call.normal.narrow = record->narrow;
        call.normal.references = record->references;
      }
    }
  };
  auto publish = [&](std::size_t id, Published result, const Source* source = nullptr,
                     std::uint32_t writes = UINT32_MAX,
                     std::vector<ParameterWriteRanges> parameter_writes = {}) -> Proof {
    if (!summaries_ || (return_checks && id == index)) return {result};
    if (result.Status() == Summary::kUnproven) {
      // A failed walk may populate an empty slot, never erase a closed
      // contract or another reader's component reservation.
      Published empty;
      summaries_[id].compare_exchange_strong(empty, result, std::memory_order_relaxed);
      return {result};
    }
    const bool stateful = source && result.shape == Published::stateful_shape;
    const auto narrow = stateful ? result.inputs & ~source->stateful.wide_inputs : 0u;
    const auto refs = stateful ? source->stateful_references : 0u;
    std::optional<detail::IntegerCallFacts> integers;
    if (source && (stateful || (result.Status() == Summary::kPrivateNoAbrupt &&
                                (result.shape & Published::present))))
      integers = detail::CollectIntegerCallFacts(*source);
    if (!result.TracksPreservedWrites()) writes = UINT32_MAX;
    const bool partial = writes && writes != UINT32_MAX;
    if (source && (result.Status() == Summary::kTailEnvironment || !parameter_writes.empty() ||
                   partial || narrow || refs || integers || !source->parameter_layouts.empty() ||
                   !source->element_layouts.empty())) {
      const auto& record = proofs_->Install(id, result, static_cast<std::uint16_t>(narrow),
                                           static_cast<std::uint16_t>(refs), writes,
                                           *source, integers, std::move(parameter_writes));
      Published tag(record.abi.Status());
      tag.shape = Published::extended_shape;
      tag = tag.WithGuarantees(record.abi.Contract());
      summaries_[id].store(tag, std::memory_order_release);
      return {record.abi, &record};
    }
    if (!writes) result.state |= Published::untouched_saved;
    summaries_[id].store(result, std::memory_order_relaxed);
    return {result};
  };
  auto lookup = [&](std::size_t id) -> Proof {
    const auto result = summaries_[id].load(std::memory_order_acquire);
    if (result.shape != Published::extended_shape) return {result};
    const auto& record = proofs_->Get(id);
    return {record.abi, &record};
  };
  const auto unbound_root = [&](std::size_t site) {
    const auto& point = root.flow.graph[site];
    if (point.operation->register_target && !point.target_observed && root.flow.sealed_reads) {
      const auto& reads = *root.flow.sealed_reads;
      return UnboundRegisterTarget(point, site, reads, reads.Find(site, RegisterFacts::Purpose::kCallTarget),
                                   evidence, inputs);
    }
    return UnboundTransfer(point, site, AddressCoordinates(functions_[index].start).second);
  };
  std::optional<Failure> route_failure;
  bool blocked_before_abi = false;
  bool preemptible_dependency = false;
  bool rejected_external_writer = false;
  auto reject = [&]() -> Result {
    // Only propagate through first dependencies. A preceding call could
    // change the continuation or leave a recursive component unresolved.
    blocked_before_abi = blocked_before_abi && !return_checks && root.Visited().size() == 1 &&
        std::ranges::all_of(frames, [](const CallFrame& frame) { return frame.Visited().size() <= 1; });
    const auto rejected = Published::Rejected(blocked_before_abi, preemptible_dependency);
    const bool projected = root.terminal_calls;
    root.RestoreContinuations();
    // Every frame depends on this failed proof. Report at the root call site
    // regardless of whether the callee was solved here or by another reader.
    if (!return_checks)
      for (auto& frame : frames) publish(frame.id, rejected);
    publish(root.id, rejected);
    if (root.pending_resume) return root.MissingResume();
    if (!projected && root.deferred_register != SIZE_MAX)
      return unbound_root(root.deferred_register);
    if (route_failure) return *route_failure;
    // With no closed projection the original binding failure still
    // governs. Never forward argument facts through an unbound site.
    if (!projected && root.first_unbound != SIZE_MAX)
      return unbound_root(root.first_unbound);
    // The root was decoded and its direct destinations were resolved,
    // but a child prevented the ABI walk. Project the actual argument
    // definitions on this same graph. No speculative value enters a proof.
    const auto& flow = root.flow;
    if (root.first_unbound == SIZE_MAX && arguments && inputs && model_ == AddressModel::kFixed &&
        !flow.has_register_targets && !functions_[index].exceptions &&
        !functions_[index].fragmented_instructions) {
      using Purpose = RegisterFacts::Purpose;
      const auto start = std::get<artifact::VirtualAddress>(functions_[index].start).value;
      // Without an address seed only entry identities are of interest.
      // Conditional frame survival cannot justify a target or a file read.
      const bool conditional = !flow.materializes_address && flow.calls.size() > 1;
      const auto facts = ProveRegisterReads(flow, target_.roles, CallDomain{start, true, true, conditional}, inputs);
      for (const auto& read : facts.reads) {
        const auto& point = flow.graph[read.instruction];
        if (read.purpose == Purpose::kCallbackInput && read.value < 32 && (inputs & (1u << read.value))) {
          arguments->push_back({index, point.Word(read.instruction) * 4, point.target,
                                artifact::ForwardedInput{static_cast<unsigned>(read.value), conditional},
                                read.argument, {}});
          continue;
        }
        if (!flow.materializes_address) continue;
        if (read.purpose == Purpose::kPointerTable) {
          arguments->push_back({index, point.Word(read.instruction) * 4, point.target,
                                artifact::VirtualAddress{read.value}, read.argument, {}});
          continue;
        }
        std::optional<std::uint64_t> slot;
        auto address = read.value;
        if (read.purpose == Purpose::kPointerSlot) {
          const auto value = InitialPointer(windows, address, target_.data_order);
          if (!value) continue;
          slot = address;
          address = *value;
        } else if (read.purpose != Purpose::kCodeArgument) continue;
        const auto* candidate = FindAddress({0, address});
        if (!candidate || functions_[candidate->index].preemptible ||
            !functions_[candidate->index].refusal.empty() || functions_[candidate->index].code.empty())
          continue;
        arguments->push_back({index, point.Word(read.instruction) * 4, point.target,
                              candidate->index, read.argument, slot});
      }
    }
    // A recursive edge may have been deferred before a later call failed.
    // A warm traversal would reject at the first such edge.
    const auto visited = root.Visited();
    auto site = visited.back();
    for (const auto earlier : visited.first(visited.size() - 1)) {
      if (active.contains(root.flow.graph[earlier].target)) {
        site = earlier;
        break;
      }
    }
    if (evidence) {
      evidence->verification.dependency_blocked_before_abi = blocked_before_abi;
      evidence->verification.preemptible_dependency = preemptible_dependency;
    }
    Failure failure{root.flow.graph[site].Word(site) * 4, "unproven_callee", Stage::kControl};
    failure.rejected_external_writer = rejected_external_writer && site == visited.back();
    return failure;
  };
  if (auto failure = enter(root)) {
    publish(index, Published::Rejected(true, failure->reason == "preemptible_call_target"));
    if (evidence && root.pending_resume) expose_prefix(true);
    if (evidence && (evidence->summary.reading_no_local_exit ||
                     !evidence->summary.calls.empty() || !evidence->reading_jumps.empty() ||
                     !evidence->reading_stops.empty() || evidence->summary.incomplete_continuation))
      ReadControl(index, root.flow, *evidence, resume_point);
    return *failure;
  }
  using Step = graph::ComponentStep<std::size_t>;
  auto attach_environment = [&](CallFrame& caller, std::size_t site, const Proof& proof) {
    const auto& flow = caller.flow;
    const auto& tail = *flow.graph[site].operation;
    if (caller.effects.return_checks ||
        tail.op != Op::kTailCall || !tail.PlainDirectCall() ||
        functions_[caller.id].exceptions || flow.has_register_targets)
      return false;
    if (proof.record) {
      // A local return can bypass a mapping result. A plain state
      // transfer below makes no claim about any result or service.
      if (!proof.record->mapping || flow.boundaries.environment_transfer ||
          flow.boundaries.return_site || flow.calls.size() != 1) return false;
      caller.effects.tail_mapping = proof.record->mapping.get();
    } else {
      if (flow.boundaries.other_exit || flow.boundaries.abrupt_exit ||
          functions_[caller.id].fragmented_instructions) return false;
      // Check all call sites once, while the caller graph is immutable.
      if (!caller.forwards_supervisor && flow.boundaries.environment_transfer &&
          !SupportsSupervisorResumption(flow)) return false;
      caller.forwards_supervisor = true;
    }
    caller.effects.guarantees = {};
    caller.effects.private_writes = false;
    caller.effects.callee_preserved_writes = UINT32_MAX;
    return true;
  };
  auto attach_store_effect = [&](CallFrame& caller, std::size_t site, const Proof& proof) {
    const auto& op = *caller.flow.graph[site].operation;
    // AAPCS validates a restored frame at the terminal transfer. No live
    // save belongs to this caller afterwards. An enclosing BL still cannot
    // assume the destination is disjoint from its own stack.
    if (!op.PlainDirectCall() &&
        (model_ == AddressModel::kSections || !caller.flow.BoundRegisterCall(caller.flow.graph[site])))
      return false;
    const bool stateful = proof.abi.Status() == Summary::kTailWriter;
    std::span<const ParameterWriteRanges> ranges;
    if (stateful && proof.record) ranges = proof.record->parameter_writes;
    if (op.op == Op::kTailCall) {
      ++caller.writer_tails;
      caller.forwards_single_store |= !stateful;
      caller.effects.private_writes = false;
    } else if (caller.effects.return_checks) {
      // The callee itself returns normally, but can modify a caller save.
      // It has no disjoint footprint or private-frame guarantee.
      caller.effects.private_writes = false;
      // Without a complete footprint, even a named argument may describe
      // only part of the writes. Keep the external barrier and check all
      // possible frame arguments, including through a forwarding wrapper.
      if (stateful && ranges.empty()) caller.effects.external_write_sites.push_back({site});
      // Retain the closed callee's ranges for checked alias observations.
    } else if (!caller.flow.derives_stack || (ranges.empty() && !proof.abi.HasStoreProjection())) {
      rejected_external_writer = &caller == &root && stateful;
      return false;
    }
    // Ordinary calls still need a footprint proof in the caller's ABI
    // state at every reachable visit, before attaching any local syntax.
    caller.effects.guarantees.Intersect(proof.abi.Contract());
    proof.Attach(caller.effects, site);
    // The raw adapter has no result signature. Give the ABI walk only
    // the destinations needed for the frame check and tail projection.
    if (proof.abi.StateOnlyWriter())
      caller.effects.state_calls.push_back(StateCall{site, {0, proof.abi.StateWriteBases()}});
    caller.effects.state_calls.back().parameter_writes = ranges;
    return true;
  };
  auto attach_leaf_writer = [&](CallFrame& caller, std::size_t site, bool checked_child,
                               std::uint32_t bases = UINT32_MAX) {
    const auto& op = *caller.flow.graph[site].operation;
    if (!caller.effects.return_checks) {
      rejected_external_writer = &caller == &root && op.op == Op::kCall && op.PlainDirectCall();
      return false;
    }
    // The checked root already validated register tails. Ordinary register
    // calls need the same sealed entry proof for raw and typed writers.
    if (op.op == Op::kTailCall) {
      if (!checked_child || (!op.PlainDirectCall() && !op.register_target)) return false;
    } else if (op.op != Op::kCall ||
               (!op.PlainDirectCall() && !caller.flow.BoundRegisterCall(caller.flow.graph[site]))) {
      return false;
    }
    caller.effects.external_write_sites.push_back({site, bases});
    caller.effects.private_writes = false;
    caller.effects.guarantees = {};
    return true;
  };
  auto attach_store = [&](CallFrame& caller, std::size_t site, const Proof& proof) {
    const auto& op = *caller.flow.graph[site].operation;
    // A checked tail has no local reload after the transfer. The entry
    // snapshot is tested before any child effect, and enclosing callers
    // still treat the whole checked body as an external writer.
    const bool checked_tail = caller.effects.return_checks && op.op == Op::kTailCall;
    if (!checked_tail && !proof.abi.StateOnlyWriter()) return attach_store_effect(caller, site, proof);
    if (proof.abi.Status() == Summary::kTailWriter && proof.record &&
        !proof.record->parameter_writes.empty() && !caller.effects.return_checks)
      return attach_store_effect(caller, site, proof);
    if (op.op != Op::kTailCall) {
      if (!attach_leaf_writer(caller, site, false, proof.abi.StateWriteBases())) return false;
      if (caller.effects.checked) {
        auto& writer = caller.effects.external_write_sites.back();
        if (proof.abi.Status() == Summary::kTailWriter && proof.record)
          writer.raw_writes = proof.record->parameter_writes;
        writer.state_return = proof.abi.Contract().Proves(ir::CallGuarantee::kReturnConvention);
      }
      return true;
    }
    // The ABI walk still validates the outgoing frame. Leave this edge
    // on the full register-state adapter without inventing a result.
    if (!op.PlainDirectCall() || !proof.abi.Contract().Proves(ir::CallGuarantee::kReturnConvention))
      return false;
    if (proof.abi.Status() == Summary::kTailWriter) ++caller.writer_tails;
    else ++caller.opaque_writer_tails;
    caller.effects.private_writes = false;
    caller.effects.guarantees.Intersect(proof.abi.Contract());
    caller.effects.callee_preserved_writes = UINT32_MAX;
    return true;
  };
  // Only an exact closed target can discharge a normal successor.
  // Ordinary calls retain their architectural link write.
  auto attach_abrupt = [&](CallFrame& caller, std::size_t site, ir::CallContract contract) {
    const auto& op = *caller.flow.graph[site].operation;
    const auto& fn = functions_[caller.id];
    const auto& exits = caller.flow.boundaries;
    const auto& point = caller.flow.graph[site];
    const bool sealed_target = caller.flow.IndependentRegisterCall(point);
    if ((!op.PlainDirectCall() && !sealed_target) || fn.exceptions ||
        fn.fragmented_instructions || exits.environment_transfer || exits.other_exit ||
        caller.effects.return_checks || contract.MayReturnNormally() ||
        (op.op == Op::kCall && !may_prune(caller)))
      return false;
    // A private stack spill before a fault remains a real write. It
    // cannot reach the caller frame at a verified call boundary.
    caller.effects.guarantees.Intersect(contract);
    caller.effects.private_writes &= contract.Proves(ir::CallGuarantee::kPreservesCallerFrame);
    caller.effects.callee_preserved_writes = UINT32_MAX;
    if (op.op == Op::kCall) {
      caller.flow.graph[site].ordinary_call_no_return = true;
      caller.terminal_calls = true;
    } else {
      caller.forwards_abrupt = true;
      --caller.returning_tails;
    }
    return true;
  };
  auto advance = [&](std::size_t current) -> Step {
    auto& frame = at(current);
    while (frame.AdvanceCall()) {
      const auto site = frame.Visited().back();
      const auto& point = frame.flow.graph[site];
      const auto id = point.target;
      if (frame.first_unbound != SIZE_MAX && RequiresBinding(id)) {
        blocked_before_abi = true;
        preemptible_dependency = id != SIZE_MAX;
        if (!current && !frame.pending_resume && (frame.terminal_calls || frame.deferred_register == SIZE_MAX))
          route_failure = unbound_root(site);
        return {Step::kReject};
      }
      frame.returning_tails += point.operation->op == Op::kTailCall;
      if (return_checks && id == index) return {Step::kReject};
      // The export owns these adapters. Their availability does not depend
      // on a previous failed strict walk or an image-wide cache publication.
      // Select the checked edge only at this root, never inside a child SCC.
      if (!current && checked && !checked->available.empty() &&
          std::ranges::binary_search(checked->available, id)) {
        if (!attach_leaf_writer(frame, site, true)) return {Step::kReject};
        checked->dependencies.push_back(id);
        continue;
      }
      // A restored direct tail needs the return convention, but has no
      // local continuation requiring a private frame. Environment and
      // abrupt summaries still reject both fresh and cached attachments.
      if (!current && checked && point.operation->op == Op::kTailCall) {
        if (!point.operation->PlainDirectCall()) return {Step::kReject};
        checked->checks_closed_tail = true;
        frame.effects.entry_region = true;
      }
      // Never wait for an in-progress dependency in another reader.
      const auto summary = lookup(id);
      const auto status = summary.abi.Status();
      if (status == Summary::kTailEnvironment) {
        if (!attach_environment(frame, site, summary)) return {Step::kReject};
        continue;
      }
      const auto contract = summary.abi.Contract();
      if (contract.Proves(ir::CallGuarantee::kReturnConvention) &&
          contract.Proves(ir::CallGuarantee::kPreservesCallerFrame)) {
        frame.effects.guarantees.Intersect(contract);
        summary.Attach(frame.effects, site);
        continue;
      }
      if (status == Summary::kSingleStore || status == Summary::kTailWriter ||
          status == Summary::kOpaqueWriter) {
        if (!attach_store(frame, site, summary)) return {Step::kReject};
        continue;
      }
      if (status == Summary::kUnproven) {
        if (!attach_abrupt(frame, site, contract)) {
          blocked_before_abi = summary.abi.BlockedBeforeAbi();
          preemptible_dependency = summary.abi.PreemptibleDependency();
          return {Step::kReject};
        }
        continue;
      }
      if (const auto it = active.find(id); it != active.end()) {
        frame.self_edge |= current == it->second;
        return {Step::kActive, it->second};
      }
      frames.push_back(CallFrame{id});
      frames.back().parent = current;
      if (auto failure = enter(frames.back())) {
        blocked_before_abi = true;
        preemptible_dependency = failure->reason == "preemptible_call_target";
        return {Step::kReject};
      }
      return {Step::kChild, frames.size()};
    }
    return {Step::kEnd};
  };
  std::optional<Result> output;
  // Capture this walk's actual closed root, never a second cache observation.
  // In particular, neither a checked wrapper nor a pending component qualifies.
  ir::CallContract entry_contract;
  bool environment_return_candidate = false;
  auto finish = [&](std::size_t current, bool closes, std::size_t& parent) {
    auto& frame = at(current);
    parent = frame.parent;
    frame.effects.table = functions_[frame.id].exceptions.get();
    if (frame.effects.table) PlanCleanups(frame.id, frame.flow, frame.effects);
    if (frame.effects.return_checks && !checked->dependencies.empty()) {
      auto& ids = checked->dependencies;
      std::ranges::sort(ids);
      ids.erase(std::ranges::unique(ids).begin(), ids.end());
      frame.effects.checked_dependencies = ids;
      // Keep the raw machine state across calls. A failed guard must
      // bypass all remaining writes, including result publication.
      frame.effects.entry_region = true;
      checked->registers.general |= std::uint32_t{1} << target_.roles.link;
    }
    const bool abrupt_calls = frame.forwards_abrupt || frame.terminal_calls;
    const bool recursive = frame.self_edge || current < frames.size();
    const bool independent = closes && !recursive;
    if (frame.pending_resume && !frame.terminal_calls) return false;
    if (abrupt_calls && !independent) return false;
    auto solve_frame = [&]() -> Result {
      if (frame.terminal_calls) return SolveClosedCalls(frame, target_, solve_);
      if (!frame.flow.has_exit) return Failure{0, "no_proven_return", Stage::kControl};
      return solve_(frame.flow, target_, frame.effects);
    };
    auto result = solve_frame();
    if (frame.effects.return_checks) {
      // A failed ABI transfer can stop before visiting the first return.
      // Preserve that failure, but never accept a body without a return.
      if (!closes || current || frame.self_edge || !frames.empty() ||
          (!frame.effects.has_return_path && std::holds_alternative<Source>(result)))
        result = Failure{0, "unsupported_checked_control", Stage::kControl};
      output.emplace(std::move(result));
      return true;
    }
    const auto& fn = functions_[frame.id];
    const bool checkable = independent && std::holds_alternative<Source>(result) &&
                           frame.CheckableEnvironmentReturn(fn);
    if (!current) environment_return_candidate = checkable;
    // A returning ordinary call contributes effects and a continuation,
    // not an exit from this function. Once its dependencies have closed,
    // the reachable exits alone decide whether a normal result can escape.
    if (independent && frame.effects.local_abi_verified && std::holds_alternative<Source>(result) &&
        !fn.exceptions && !fn.fragmented_instructions &&
        frame.flow.boundaries.OnlyAbruptExits(frame.forwards_abrupt, frame.returning_tails)) {
      const auto closed = Published::AbruptOnly(frame.effects.private_writes);
      const auto proof = publish(frame.id, closed.WithGuarantees(frame.effects.guarantees));
      if (!current) {
        if (evidence) entry_contract = proof.abi.Contract();
        output.emplace(std::move(result));
        return true;
      }
      active.erase(frame.id);
      frames.resize(current - 1);
      auto& caller = at(parent);
      return attach_abrupt(caller, caller.Visited().back(), proof.abi.Contract());
    }
    const bool private_return = frame.effects.local_abi_verified &&
        frame.effects.has_return_path && frame.effects.private_writes;
    // A source adapter is additionally required to execute a strict caller.
    const bool proven = private_return && std::holds_alternative<Source>(result);
    // An open component's ABI contract is conditional on all its members.
    if (!closes) return proven;
    if (recursive &&
        (!proven || !HasReturnPaths(root, frames, active, current)))
      return false;
    if (const auto* writer = std::get_if<Source>(&result);
        writer && !recursive && !proven && !abrupt_calls &&
        frame.effects.has_return_path && !frame.effects.cleanup) {
      Published proof{Summary::kUnproven};
      // Only a direct tail can pass the original environment response
      // through unchanged. No ordinary-call ABI guarantee follows.
      const auto forwards_mapping = [&] {
        using Request = artifact::MappingRequest;
        if (frame.effects.table || (!frame.flow.calls.empty() && !frame.effects.tail_mapping) ||
            writer->mapping_requests.size() != 1)
          return false;
        const auto& request = writer->mapping_requests.front();
        if (request.action == Request::Action::kMap)
          return request.result_on_normal_return.has_value();
        return request.on_normal_return == Request::ReturnOutcome::kSucceeded;
      };
      const bool supervisor = writer->mapping_requests.empty() && checkable;
      if (supervisor || forwards_mapping())
        proof = Published{Summary::kTailEnvironment};
      else if (writer->store_bits && (frame.flow.calls.empty() || frame.flow.BareDirectTail()))
        proof = Published::From(Summary::kSingleStore, *writer);
      else if (PlainTailWriter(frame)) {
        const auto bases = frame.effects.parameter_writes.inputs;
        proof = writer->stateful.result_bits ? Published::From(Summary::kTailWriter, *writer, bases)
                                             : Published::StateWriter(bases, true);
      }
      // A restored tail has no caller-owned continuation or live saves.
      // Keep the whole state adapter even for ordered or opaque effects.
      // Never infer the wrapper's write bases from its own stores alone.
      if (proof.Status() == Summary::kUnproven && frame.effects.local_abi_verified &&
          !frame.flow.boundaries.environment_transfer && frame.effects.local_stack_writes &&
          !frame.effects.table && frame.opaque_writer_tails + frame.writer_tails +
              frame.effects.private_calls == frame.flow.calls.size()) {
        proof = Published::StateWriter(frame.flow.calls.empty()
            ? frame.effects.parameter_writes.inputs : UINT32_MAX);
      }
      if (proof.Status() != Summary::kUnproven) {
        auto& footprint = frame.effects.parameter_writes;
        const auto bases = proof.StateOnlyWriter() ? proof.StateWriteBases() : proof.StatefulWrites();
        const bool bounded = proof.Status() == Summary::kTailWriter &&
            footprint.inputs && footprint.inputs != UINT32_MAX && footprint.inputs == bases;
        const auto attached = publish(frame.id, proof.WithGuarantees(frame.effects.guarantees),
                                      supervisor || (proof.StateOnlyWriter() && !bounded) ? nullptr : writer, UINT32_MAX,
                                      bounded ? std::move(footprint).Finish() : std::vector<ParameterWriteRanges>{});
        if (!current) {
          if (evidence) entry_contract = attached.abi.Contract();
          output.emplace(std::move(result));
          return true;
        }
        // Retire the writer before checking its caller. Only wrappers
        // have an active slot, which the next child can now reuse.
        if (!frame.flow.calls.empty()) active.erase(frame.id);
        frames.resize(current - 1);
        auto& caller = at(parent);
        if (proof.Status() == Summary::kTailEnvironment)
          return attach_environment(caller, caller.Visited().back(), attached);
        return attach_store(caller, caller.Visited().back(), attached);
      }
    }
    if (current && !proven) return false;
    // An abrupt effect propagates to every member of a strongly connected
    // component. Internal calls add no independent source of abrupt effects.
    // Do not expose conditional proofs to another reader.
    auto guarantees = frame.effects.guarantees;
    for (auto slot = current + 1; slot <= frames.size(); ++slot)
      guarantees.Intersect(at(slot).effects.guarantees);
    if (recursive) guarantees.Revoke(ir::CallGuarantee::kTerminates);
    const bool no_abrupt = guarantees.NoAbruptExit();
    for (auto slot = current; slot <= frames.size(); ++slot) {
      const auto& member = at(slot);
      const auto& table = functions_[member.id].exceptions;
      if (!table) continue;
      ir::ExceptionRouteCursor<artifact::ExceptionRoute> routes(table->routes);
      for (const auto site : member.flow.calls) {
        const auto& point = member.flow.graph[site];
        if (point.operation->op != Op::kCall) continue;
        const auto offset = point.Word(site) * 4;
        const auto* route = table->verified ? routes.Find(offset) : nullptr;
        if (route && (!route->target || no_abrupt)) continue;
        // A may-fault caller can still have a non-throwing callee.
        if (route && !active.contains(point.target) &&
            summaries_[point.target].load(std::memory_order_relaxed).Contract().NoAbruptExit())
          continue;
        if (route && member.effects.FrameVerified(site) &&
            member.effects.cleanup &&
            member.effects.cleanup->edges.contains(site))
          continue;
        if (!current && !recursive)
          route_failure = Failure{
              offset,
              !table->verified                  ? "unverified_exception_table"
              : !route                          ? "uncovered_exception_call"
              : table->RequiresMatching(*route) ? "unmodeled_exception_handler"
              : !member.effects.FrameVerified(site)
                  ? "unverified_unwind_frame"
                  : "unmodeled_exception_cleanup",
              Stage::kControl};
        return false;
      }
    }
    const auto summary = !proven ? Summary::kUnproven
                         : no_abrupt ? Summary::kPrivateNoAbrupt
                                     : Summary::kPrivate;
    Proof proof{Published{summary}.WithGuarantees(guarantees)};
    if (recursive) {
      // Mark the entire verified component before a reader can consume
      // any member as a closed callee. Parallel walks never wait or
      // downgrade an already published slot back to unknown.
      const auto pending = proof.abi.PendingComponent();
      for (auto slot = current; slot <= frames.size(); ++slot) {
        Published empty;
        summaries_[at(slot).id].compare_exchange_strong(empty, pending, std::memory_order_relaxed);
      }
      proof.abi = pending.ComponentContract();
    } else {
      // A cached edge can hide the backedge from this particular walk.
      // Keep the entry's local Source but do not export its signature as
      // a new interprocedural proof. The acquire in lookup orders the
      // member marks before this load, even for a partially warm chain.
      const auto prior = proven && !frame.flow.calls.empty()
                             ? summaries_[frame.id].load(std::memory_order_relaxed)
                             : Published{};
      if (prior.IsComponent()) {
        proof.abi = prior.ComponentContract();
      } else {
        const auto* source = proven ? &std::get<Source>(result) : nullptr;
        const auto abi = source ? Published::From(summary, *source)
                                : Published{summary};
        proof = publish(frame.id, abi.WithGuarantees(guarantees), source, frame.effects.preserved_writes);
      }
    }
    if (current) {
      auto& caller = at(parent);
      caller.effects.guarantees.Intersect(proof.abi.Contract());
      proof.Attach(caller.effects, caller.Visited().back());
    }
    for (auto slot = current; slot <= frames.size(); ++slot) {
      const auto id = at(slot).id;
      if (recursive) summaries_[id].store(proof.abi, std::memory_order_release);
      if (current) active.erase(id);
    }
    if (!current) {
      if (evidence) entry_contract = proof.abi.Contract();
      output.emplace(std::move(result));
    } else {
      frames.resize(current - 1);
    }
    return true;
  };
  // Active slots are discovery numbers. Retired suffixes can be reused.
  if (!graph::VisitComponentTree(
          std::size_t{0}, advance, [](auto slot) { return slot; },
          [&](auto slot) -> auto& { return at(slot).low; }, finish))
    output.emplace(reject());
  if (root.pending_resume && std::holds_alternative<Failure>(*output)) {
    root.RestoreContinuations();
    const auto failure = root.MissingResume();
    if (evidence) {
      expose_prefix(true);
      ReadControl(index, root.flow, *evidence, resume_point);
    }
    return failure;
  }
  if (evidence) {
    evidence->verification.local_abi_verified = root.effects.local_abi_verified;
    const bool refused = std::holds_alternative<Failure>(*output);
    if (refused) root.RestoreContinuations();
    // A sequential supervisor response can replace every register. Only
    // a plain return to the observed link may leave the checked wrapper.
    // No fact about the service number or mapping outcome is required.
    const auto& fn = functions_[index];
    evidence->verification.environment_return_candidate = !refused && environment_return_candidate;
    if (!fn.fragmented_instructions || (refused && root.flow.calls.empty())) {
      const auto* failure = std::get_if<Failure>(&*output);
      if (failure && failure->reason == "unproven_register_target" &&
          root.first_unbound != SIZE_MAX && root.flow.sealed_reads)
        evidence->summary = DescribeCalls(index, root.flow, CallResolution::kPartial, evidence,
                                         failure->offset, inputs, report_only);
      else
        evidence->summary = refused ? rejected_summary()
                                    : DescribeCalls(index, root.flow, CallResolution::kBound);
    }
    if (!refused && evidence->summary.decoded)
      evidence->summary.entry_guarantees = ProjectGuarantees(entry_contract);
    if (refused && (!evidence->summary.calls.empty() ||
                    std::get<Failure>(*output).stage == Stage::kCallingConvention))
      ReadControl(index, root.flow, *evidence);
  }
  // The completed frontier excludes unreachable continuations of terminal
  // calls. Report only resolved sites from this solve, including warm hits.
  if (bound_targets && std::holds_alternative<Source>(*output)) {
    for (auto site : root.Visited()) bound_targets->push_back(root.flow.graph[site].target);
  }
  return std::move(*output);
}
}  // namespace abcd::native

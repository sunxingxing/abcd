// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <functional>
#include <map>
#include <mutex>
#include <queue>
#include <ranges>
#include <set>
#include <tuple>

#include "abcd/abi/aapcs64.h"
#include "abcd/abi/linux_arm64.h"
#include "abcd/abi/sysv_arm64.h"
#include "abcd/arm64/decode.h"
#include "abcd/artifact/call_binding.h"
#include "abcd/artifact/dispatch_table.h"
#include "abcd/artifact/frontend.h"
#include "abcd/artifact/return_uses.h"
#include "abcd/elf/image.h"
#include "abcd/native/recover.h"

namespace abcd::artifact {
FunctionImports::FunctionImports(const Backend& consumer) : consumer_(consumer.Describe()) {
  const auto* module = consumer_.module;
  if (!module || module->incomplete || module->incomplete_versions || !module->import_writes) return;
  needed_.insert(module->needed.begin(), module->needed.end());
  // One declaration can supply several independently validated slots.
  // A data relocation or an unsupported type cannot establish this use.
  std::set<std::uint64_t> procedures;
  for (auto id : module->procedure_slots)
    procedures.insert((*module->import_writes)[id].symbol_index);
  for (const auto& symbol : module->undefined_symbols) {
    if (!symbol.external_lookup) continue;
    if (symbol.kind != SymbolKind::kFunction &&
        !(symbol.kind == SymbolKind::kUntyped && procedures.contains(symbol.index))) continue;
    if (!symbol.version) {
      unversioned_[symbol.name].push_back(&symbol);
      continue;
    }
    if (!needed_.contains(symbol.version->dependency)) continue;
    requests_[{symbol.version->dependency, symbol.name, symbol.version->name}].push_back(&symbol);
  }
}

const ModuleInfo* FunctionImports::CompatibleModule(const Backend& provider, Requirement requirement) const {
  const auto description = provider.Describe();
  const auto* module = description.module;
  if (!module || !module->function_provider || description.format != consumer_.format ||
      description.bits != consumer_.bits || description.order != consumer_.order ||
      description.machine != consumer_.machine) return {};
  if (requirement != Requirement::kVersioned) {
    const bool direct = requirement == Requirement::kUnversioned;
    return !unversioned_.empty() && needed_.contains(module->name) == direct ? module : nullptr;
  }
  const auto first = requests_.lower_bound({module->name, {}, {}});
  return first == requests_.end() || std::get<0>(first->first) != module->name ? nullptr : module;
}

FunctionImports::Requests FunctionImports::Unversioned(std::string_view name) const {
  const auto found = unversioned_.find(name);
  if (found == unversioned_.end()) return {};
  return found->second;
}

FunctionImports::Requests FunctionImports::Find(
    const ModuleInfo& module, const VersionedSymbol& symbol, Requirement requirement) const {
  if (!symbol.externally_visible) return {};
  if (requirement != Requirement::kVersioned)
    return symbol.non_default ? Requests{} : Unversioned(symbol.name);
  if (!symbol.version) return {};
  const auto found = requests_.find({module.name, symbol.name, *symbol.version});
  if (found == requests_.end()) return {};
  return found->second;
}

static std::optional<std::size_t> ProviderEntry(const Backend& provider, VirtualAddress address) {
  const auto location = provider.LocateCode(address);
  const auto functions = provider.Functions();
  if (!location || location->offset || location->function >= functions.size()) return {};
  const auto& fn = functions[location->function];
  if (!fn.refusal.empty() || fn.code.empty()) return {};
  return location->function;
}

std::vector<FunctionImports::ResolverDeclaration> FunctionImports::MatchResolvers(
    const Backend& provider, Requirement requirement) const {
  const auto* module = CompatibleModule(provider, requirement);
  if (!module) return {};
  std::vector<ResolverDeclaration> result;
  for (const auto& resolver : module->resolvers) {
    const auto* symbol = std::get_if<VersionedSymbol>(&resolver.origin);
    if (!symbol) continue;
    const auto imports = Find(*module, *symbol, requirement);
    if (imports.empty()) continue;
    const auto entry = ProviderEntry(provider, resolver.entry);
    for (const auto* request : imports)
      result.push_back({request->index, symbol->index, resolver.entry, entry, symbol->weak, symbol->non_default,
                        request->kind == SymbolKind::kUntyped});
  }
  return result;
}

std::vector<FunctionImports::Reference> FunctionImports::Match(
    const Backend& provider, Requirement requirement) const {
  const auto* module = CompatibleModule(provider, requirement);
  if (!module) return {};
  std::vector<Reference> result;
  if (requirement != Requirement::kVersioned) {
    for (const auto& symbol : module->unversioned_functions) {
      const auto imports = Unversioned(symbol.name);
      if (imports.empty()) continue;
      const auto entry = ProviderEntry(provider, symbol.entry);
      if (!entry) continue;
      for (const auto* request : imports)
        result.push_back({request->index, symbol.index, *entry, symbol.entry, symbol.weak, false,
                          request->kind == SymbolKind::kUntyped});
    }
  }
  const auto functions = provider.Functions();
  for (std::size_t i = 0; i < functions.size(); ++i) {
    const auto& fn = functions[i];
    const auto* address = std::get_if<VirtualAddress>(&fn.start);
    if (!address || !fn.refusal.empty() || fn.code.empty()) continue;
    bool located = false;
    for (const auto& symbol : fn.versioned_symbols) {
      const auto imports = Find(*module, symbol, requirement);
      if (imports.empty()) continue;
      if (!located) {
        if (ProviderEntry(provider, *address) != i) break;
        located = true;
      }
      for (const auto* request : imports)
        result.push_back({request->index, symbol.index, i, *address, symbol.weak, symbol.non_default,
                          request->kind == SymbolKind::kUntyped});
    }
  }
  return result;
}

namespace {
void PreserveReadingBoundaries(RecoveryEvidence::ConditionalBody& view, const RecoveryEvidence& local) {
  view.omits_handlers = local.summary.reading_omits_handlers;
  view.stops = local.reading_stops;
  // Do not transfer open-adapter witnesses into a hypothetical reading.
  view.jumps.reserve(local.reading_jumps.size());
  for (const auto& jump : local.reading_jumps)
    view.jumps.push_back({jump.offset, jump.target_register});
  view.fragment |= view.omits_handlers || !view.stops.empty() || !view.jumps.empty();
}

const VersionedSymbol* TerminalDefinition(const Backend& backend, const ReadingCall& call) {
  if (!call.address) return nullptr;
  if (call.procedure_definition) {
    // The relocation identifies one exact symbol even among aliases.
    const auto entry = ProcedureEntries(backend).Find(*call.procedure_definition);
    return entry ? entry->version : nullptr;
  }
  // A direct branch has only a physical destination. Do not choose a
  // symbol by name from multiple definitions or infer a version by order.
  const auto entry = ProcedureEntries(backend).FindPreemptible(call);
  if (!entry) return nullptr;
  const auto& fn = backend.Functions()[*entry];
  if (!fn.aliases.empty() || fn.versioned_symbols.size() != 1) return nullptr;
  const auto& version = fn.versioned_symbols.front();
  return version.name == call.symbol ? &version : nullptr;
}

using Terminal = RecoveryEvidence::ConditionalBody::NonreturningCall;
using Declaration = Terminal::LocalChain::Symbol;

std::optional<Declaration> TerminalDeclaration(const Backend& backend, const ModuleInfo& module,
                                               const ReadingCall& call) {
  if (call.imported) {
    const auto* symbol = module.FindUndefined(call.imported->symbol_index);
    if (!symbol || call.preemptible || call.procedure_definition || !abi::DeclaresNoNormalReturn(*symbol)) return {};
    return std::cref(*symbol);
  }
  const auto* definition = TerminalDefinition(backend, call);
  if (!definition || !abi::DeclaresNoNormalReturn(*definition, module.name)) return {};
  return std::cref(*definition);
}

// One primary decode and immutable linkage per backend. Cache both closed
// suffixes and refusals. A cycle without a declaration cannot seed itself.
class TerminalChains {
  using Binding = Terminal::LocalChain::Binding;
  // Only after Target has verified the physical entry.
  static Binding BindingOf(const ReadingCall& call) {
    if (call.function) return Binding::kLocalEntry;
    return call.procedure_definition ? Binding::kProcedureDefinition : Binding::kPreemptible;
  }

 public:
  explicit TerminalChains(bool allow_local) : allow_local_(allow_local) {}

  std::optional<Terminal::LocalChain> Find(const Backend& backend, const ModuleInfo& module,
                                           const native::CallIndex& calls, const ReadingCall& initial) {
    ProcedureEntries entries(backend);
    const auto index = Target(entries, initial);
    if (!index) return {};
    std::lock_guard lock(mutex_);
    auto chain = Suffix(backend, module, calls, entries, *index);
    // Only the physical suffix is shared. The caller owns its incoming edge.
    if (chain) {
      chain->entry_binding = BindingOf(initial);
      chain->assumed_local_bindings += chain->entry_binding != Binding::kLocalEntry;
    }
    return chain;
  }

 private:
  std::optional<std::size_t> Target(ProcedureEntries& entries, const ReadingCall& call) const {
    if ((call.target_register && !call.address) || call.requires_preservation || call.imported ||
        call.procedure_resolver || DescribeBinding(call).conflicting) return {};
    if (call.function) return call.function;
    if (!allow_local_) return {};
    if (!call.procedure_definition) return entries.FindPreemptible(call);
    const auto entry = entries.Find(*call.procedure_definition);
    if (!entry) return {};
    return entry->function;
  }

  std::optional<Terminal::LocalChain> Suffix(const Backend& backend, const ModuleInfo& module,
                                             const native::CallIndex& calls, ProcedureEntries& entries,
                                             std::size_t index) {
    if (auto it = suffixes_.find(index); it != suffixes_.end()) return it->second;
    using Chain = Terminal::LocalChain;
    using Branch = Chain::Branch;
    struct Coverage {
      std::size_t first, end;
    };
    struct Group {
      std::vector<Branch> sites;
      std::set<std::size_t> pending;
      bool Cover(Coverage range, Branch site) {
        auto it = pending.lower_bound(range.first);
        if (it == pending.end() || *it >= range.end) return false;
        do {
          it = pending.erase(it);
        } while (it != pending.end() && *it < range.end);
        sites.push_back(std::move(site));
        return pending.empty();
      }
    };
    std::map<std::size_t, Group> groups;
    struct Caller {
      std::size_t function, offset;
      bool tail;
      Binding binding;
      bool omits_handlers;
      std::optional<Coverage> branch{};
    };
    struct Witness {
      std::size_t function;
      Chain chain;
      bool cached = false;
      auto Key() const {
        return std::tuple{chain.exception_boundaries, chain.assumed_local_bindings, chain.hops,
                          chain.endpoint_function, chain.endpoint_offset,
                          chain.local_tail_hops, function, chain.step ? chain.step->offset : 0};
      }
      bool operator>(const Witness& other) const { return Key() > other.Key(); }
    };
    std::priority_queue<Witness, std::vector<Witness>, std::greater<>> ready;
    std::map<std::size_t, std::vector<Caller>> callers;
    std::vector<std::size_t> work{index};
    callers.try_emplace(index);
    const auto propagate = [&](Caller caller, const Chain& suffix) {
      if (caller.branch) {
        auto& group = groups.at(caller.function);
        if (!group.Cover(*caller.branch, Branch{caller.offset, caller.tail,
                                              Branch::Target{caller.binding, std::cref(suffix)}})) return;
        // Every path has a settled witness. Counts bound any single
        // path, not the sum of mutually exclusive suffixes.
        auto& sites = branches_[caller.function];
        sites = std::move(group.sites);
        std::ranges::sort(sites, {}, &Branch::offset);
        Chain chain{1, caller.function, sites.front().offset, Chain::Branches{sites}};
        chain.endpoint_omits_handlers = caller.omits_handlers;
        for (const auto& site : sites) {
          const auto* target = std::get_if<Branch::Target>(&site.destination);
          if (!target) continue;
          const auto& next = target->suffix.get();
          chain.hops = std::max(chain.hops, 1 + next.hops);
          chain.local_tail_hops = std::max(chain.local_tail_hops, site.tail + next.local_tail_hops);
          chain.exception_boundaries = std::max(chain.exception_boundaries, next.exception_boundaries);
          chain.assumed_local_bindings = std::max(chain.assumed_local_bindings,
              next.assumed_local_bindings + (target->binding != Binding::kLocalEntry));
        }
        chain.exception_boundaries += caller.omits_handlers;
        ready.push({caller.function, chain});
        return;
      }
      auto chain = suffix;
      chain.step = Chain::Step{caller.function, caller.offset, caller.tail, caller.binding, std::cref(suffix)};
      ++chain.hops;
      chain.local_tail_hops += caller.tail;
      chain.assumed_local_bindings += caller.binding != Binding::kLocalEntry;
      chain.exception_boundaries += caller.omits_handlers;
      ready.push({caller.function, chain});
    };
    // A declaration in the function itself is always a shortest witness.
    // Otherwise any required local transfer can carry a complete suffix.
    for (std::size_t i = 0; i < work.size(); ++i) {
      const auto owner = work[i];
      const auto declaration = [&](const ReadingCall& call) -> std::optional<Declaration> {
        if (call.function) return {};
        return TerminalDeclaration(backend, module, call);
      };
      const auto required = calls.RequiredResumeCalls(owner, [&](const ReadingCall& call) {
        return declaration(call).has_value();
      }, [&](const ReadingCall& call) {
        return Target(entries, call).has_value();
      });
      const auto endpoint = [&](const ReadingCall& call, Declaration symbol) {
        Chain chain{1, owner, call.offset, symbol, 0, call.tail};
        chain.endpoint_omits_handlers = required.omits_handlers;
        chain.exception_boundaries = required.omits_handlers;
        return chain;
      };
      if (!required.alternatives.empty() && std::ranges::all_of(required.alternatives,
              [&](const auto& call) { return declaration(call).has_value(); })) {
        const auto& first = required.alternatives.front();
        auto chain = endpoint(first, *declaration(first));
        auto& others = alternatives_[owner];
        for (const auto& call : std::span(required.alternatives).subspan(1))
          others.push_back({call.offset, call.tail, *declaration(call)});
        chain.alternatives = others;
        ready.push({owner, chain});
        continue;
      }
      bool direct = false;
      for (const auto& call : required.mandatory) {
        if (auto symbol = declaration(call)) {
          ready.push({owner, endpoint(call, *symbol)});
          direct = true;
          break;
        }
      }
      if (direct) continue;
      const auto subscribe = [&](const ReadingCall& call, std::optional<Coverage> branch) {
        const auto child = Target(entries, call);
        if (!child) return;
        const Caller caller{owner, call.offset, call.tail, BindingOf(call), required.omits_handlers, branch};
        auto [target, fresh] = callers.try_emplace(*child);
        if (fresh) {
          // A cached suffix must compete with newly discovered substitutes
          // at its original cost, independent of the order of root queries.
          auto it = suffixes_.find(*child);
          if (it == suffixes_.end()) work.push_back(*child);
          else if (it->second) ready.push({*child, *it->second, true});
        }
        target->second.push_back(caller);
      };
      for (const auto& call : required.mandatory) subscribe(call, {});
      if (!required.alternatives.empty()) {
        auto& group = groups[owner];
        for (std::size_t n = 0; n < required.alternatives.size(); ++n)
          group.pending.insert(group.pending.end(), n);
        for (std::size_t n = 0; n < required.alternatives.size(); ++n) {
          const auto& call = required.alternatives[n];
          if (auto symbol = declaration(call))
            group.Cover({n, n + 1}, Branch{call.offset, call.tail, *symbol});
        }
        for (const auto& [call, first, end] : required.replacements) {
          if (auto symbol = declaration(call))
            group.Cover({first, end}, Branch{call.offset, call.tail, *symbol});
          else
            subscribe(call, Coverage{first, end});
        }
        for (auto n : group.pending) subscribe(required.alternatives[n], Coverage{n, n + 1});
      }
    }
    // Each edge strictly increases (exception boundaries, assumed bindings,
    // hops). Prefer paths that need no additional exception restrictions.
    while (!ready.empty()) {
      const auto best = ready.top();
      ready.pop();
      // Link only to immutable map nodes, never to a queue temporary.
      const auto [stored, fresh] = suffixes_.emplace(best.function, best.chain);
      if (!fresh && !best.cached) continue;
      for (auto caller : callers.at(best.function)) propagate(caller, *stored->second);
    }
    // Only now can a cycle without a declaration be cached as a refusal.
    for (auto id : work) suffixes_.try_emplace(id, std::nullopt);
    return suffixes_.at(index);
  }
  const bool allow_local_;
  std::mutex mutex_;
  std::map<std::size_t, std::optional<Terminal::LocalChain>> suffixes_;
  std::map<std::size_t, std::vector<Terminal::LocalChain::Alternative>> alternatives_;
  std::map<std::size_t, std::vector<Terminal::LocalChain::Branch>> branches_;
};

// Keep the ABI assumption out of the solver and its transitive contracts.
void ProjectTerminalCall(const Backend& backend, const ModuleInfo& module, const Function& function,
                         RecoveryEvidence& evidence, const native::CallIndex& calls,
                         TerminalChains* chains = nullptr) {
  const auto bytes = function.code.size();
  const auto& summary = evidence.summary;
  const auto stop = evidence.resume_stop;
  if (module.incomplete || module.incomplete_versions || evidence.conditional_body || !summary.incomplete_continuation ||
      evidence.reading_window ||
      summary.calls.empty() || bytes < 4 || stop.begin >= stop.end || stop.end > evidence.reading.size())
    return;
  const auto& call = summary.calls.back();
  if (call.tail || call.requires_preservation || call.offset != bytes - 4)
    return;
  Terminal terminal{call.offset};
  // An independently proven register address can identify the same
  // first hop as a direct transfer. A slot alone needs its own assumption.
  if (call.target_register && !call.address) {
    // A loader declaration describes the slot, not the runtime operand.
    // Never feed this assumption to direct binding or to local chains.
    const auto& base = call.target_base_source;
    if (!call.target_load || call.conditional_target_load || call.section_target ||
        call.function || call.HasUnboundDeclaration() || DescribeBinding(call).conflicting ||
        !base || base->kind != ReadingCall::BaseSource::Kind::kPcRelative || base->computed_index) return;
    const auto slot = LoadCoordinate::LinkedSlot(function.start, *call.target_load,
        {base->value, base->offset, base->alignment_shift});
    if (!slot) return;
    const auto* write = module.FindFunctionSlot({slot->address});
    const auto* symbol = write ? module.FindUndefined(write->symbol_index) : nullptr;
    if (!symbol || !abi::DeclaresNoNormalReturn(*symbol)) return;
    terminal.loaded_import.emplace(std::cref(*symbol), slot->address, slot->bias_alignment);
  } else if (const auto declaration = TerminalDeclaration(backend, module, call)) {
    if (auto* definition = std::get_if<std::reference_wrapper<const VersionedSymbol>>(&*declaration))
      terminal.definition = &definition->get();
  } else {
    if (!chains) return;
    terminal.local_chain = chains->Find(backend, module, calls, call);
    if (!terminal.local_chain) return;
  }
  // The renderer can place another path after the terminal reply.
  // Reject intersecting edits and rebase only the untouched suffix.
  bool witnessed = false;
  for (const auto& site : evidence.reading_positions) {
    if (site.end > stop.begin && site.statement < stop.end) return;
    witnessed |= site.call_offset == call.offset && site.end <= stop.begin;
  }
  if (!witnessed) return;
  auto& view = evidence.conditional_body.emplace(RecoveryEvidence::ConditionalBody{});
  PreserveReadingBoundaries(view, evidence);
  view.environment_boundary = summary.reading_environment_boundary;
  view.fragment |= view.environment_boundary;
  view.nonreturning_call = terminal;
  view.fragment |= terminal.local_chain && terminal.local_chain->exception_boundaries;
  view.requires_local_definitions = terminal.local_chain && terminal.local_chain->assumed_local_bindings;
  // Only the reply marker changes. Keep the original reading independent.
  view.addresses = evidence.reading_addresses;
  view.text = evidence.reading;
  const auto replacement = "  return s.unexpected_normal_return(" + std::to_string(call.offset) + ");\n";
  view.text.replace(stop.begin, stop.end - stop.begin, replacement);
  view.calls = summary.calls;
  view.target_base_loads = summary.target_base_loads;
  view.target_base_selections = summary.target_base_selections;
  view.inputs = evidence.reading_inputs;
  view.positions = evidence.reading_positions;
  const auto rebase = [&](std::size_t offset) {
    return stop.begin + replacement.size() + (offset - stop.end);
  };
  for (auto& site : view.positions) {
    if (site.statement < stop.end) continue;
    site.statement = rebase(site.statement);
    site.position = rebase(site.position);
    site.end = rebase(site.end);
  }
}

template <class Policy, auto DefineFunction, auto DefineChecked, auto DefineReturnView,
          auto DefineOpenReturnObserver, auto ReplayDecoder, class Linkage>
class NativeBackend final : public Backend {
 public:
  NativeBackend(const Image& image, Description description,
                native::Target target, native::AddressModel model, const Linkage& linkage,
                std::optional<native::Decoder> decoder, std::vector<std::string_view>& observed,
                std::span<const Function> unbound, bool inferred_ranges, std::string_view platform_suffix)
      : image_(image),
        description_(description),
        target_(target),
        model_(model), linkage_(linkage), decoder_(std::move(decoder)), observed_(observed),
        unbound_(unbound), inferred_ranges_(inferred_ranges), platform_suffix_(platform_suffix),
        terminal_chains_(unbound.empty() && !inferred_ranges && model == native::AddressModel::kRebased) {}
  Description Describe() const override { return description_; }
  std::span<const Function> Functions() const override {
    return image_.functions;
  }
  Result Recover(std::size_t index, std::vector<FunctionArgument>* arguments,
                 RecoveryEvidence* evidence) const override {
    auto result = Calls().Recover(index, arguments, Policy::scalar.inputs, image_.data_windows, evidence);
    if (auto* source = std::get_if<Source>(&result)) {
      DefineFunction(*source, index);
      if (evidence && !inferred_ranges_ && unbound_.empty() && model_ == native::AddressModel::kRebased &&
          !evidence->summary.calls.empty())
        Calls().VerifyOpenCaller(index, *evidence);
    } else if (evidence && ((decoder_ && (std::get<Failure>(result).feature_disabled ||
                                         !evidence->reading_stops.empty())) ||
             (index < unbound_.size() && !unbound_[index].code.empty() && unbound_[index].refusal.empty()))) {
      ReadAlternative(index, *evidence);
      auto& view = evidence->conditional_body;
      if (view && !view->extensions.empty() && unbound_.empty() && !inferred_ranges_) {
        if (view->verified_leaf_profile)
          view->suggested_profile = view->verified_leaf_profile;
        else if (auto replay = ReplayDecoder(description_.profile, view->extensions))
          view->suggested_profile = std::move(replay->first);
      }
    }
    if (evidence && description_.module && index < image_.functions.size() &&
        std::holds_alternative<Failure>(result))
      ProjectTerminalCall(*this, *description_.module, image_.functions[index], *evidence,
                          Calls(), &terminal_chains_);
    if (evidence && !evidence->conditional_body && unbound_.empty() &&
        model_ == native::AddressModel::kRebased) {
      if (const auto* failure = std::get_if<Failure>(&result);
          failure && (failure->reason == "preemptible_call_target" ||
                      (failure->reason == "unproven_callee" && evidence->verification.preemptible_dependency))) {
        std::call_once(initialize_local_, [&] { local_reading_.emplace(Calls()); });
        ReadLocalDefinition(index, *evidence);
      }
    }
    if (evidence && CanReadPlatformAlternative(*evidence)) {
      if (const auto* failure = std::get_if<Failure>(&result);
          failure && (failure->reason == "platform_register_modified" ||
                      (failure->reason == "unproven_callee" &&
                       !evidence->verification.dependency_blocked_before_abi)))
        ReadPlatformAlternative(index, *failure, *evidence);
    }
    return result;
  }
  std::optional<ProfileDefinition> RecoverProfileDefinition(
      std::string_view profile, std::size_t index, DefinitionBinding binding,
      RecoveryEvidence* evidence) const override {
    if (!unbound_.empty() || inferred_ranges_) return {};
    const bool local = binding == DefinitionBinding::kAssumeLocal;
    if (local) {
      if (model_ != native::AddressModel::kRebased || profile != description_.profile) return {};
    } else if (profile != description_.profile &&
               (description_.profile_origin == "explicit" || platform_suffix_.empty() ||
                profile != PlatformProfile())) return {};
    ProfileDefinition definition;
    auto result = local ? LocalReplay().Recover(index, image_.data_windows, &definition.targets)
                        : (profile == description_.profile ? Calls() : PlatformReplay())
                              .Recover(index, nullptr, Policy::scalar.inputs, image_.data_windows,
                                       profile == description_.profile ? evidence : nullptr, &definition.targets);
    auto* source = std::get_if<Source>(&result);
    if (!source) return {};
    DefineFunction(*source, index);
    definition.text = std::move(source->text);
    return definition;
  }
  std::vector<std::size_t> InitialFunctionTable(VirtualAddress base) const override {
    const auto& objects = image_.data_objects;
    const auto it = std::ranges::lower_bound(objects, base.value, {}, &DataWindow::address);
    if (it == objects.end() || it->address != base.value) return {};
    return Calls().InitialFunctionTable(*it);
  }
  std::optional<CodeLocation> LocateCode(VirtualAddress address) const override {
    return Calls().LocateCode(address);
  }
  Bytes ReadOnlyData(VirtualAddress address) const override {
    return linkage_.object.ReadOnlyData(address);
  }
  std::optional<VirtualAddress> InitialDataPointer(VirtualAddress slot) const override {
    return linkage_.object.InitialDataPointer(slot);
  }
  std::vector<RelativeCodeSlot> InitialCodeSlots(
      VirtualAddress base, unsigned stride, std::uint64_t upper) const override {
    return linkage_.InitialCodeSlots(base, stride, upper);
  }
  std::string RenderReturnView(const ReturnUseSummary& use) const override {
    if (use.target >= Functions().size() || use.sites.empty() || use.members.empty() ||
        use.layout != (use.stride ? ReturnLayout::kArray : ReturnLayout::kFixed)) return {};
    const auto reg = use.sites.front().result_register;
    if (!std::ranges::all_of(use.sites, [reg](const auto& site) {
          return site.result_register == reg;
        })) return {};
    return DefineReturnView(use.target, reg, use.stride, use.members, use.displacement, use.prefix,
                            use.slice_strides, use.pointees);
  }
  std::string RenderOpenReturnObserver() const override {
    if (!target_.roles.Valid()) return {};
    return DefineOpenReturnObserver(Policy::EnvironmentReturn(target_.roles), target_.roles.link);
  }
  std::optional<CheckedSource> RenderEnvironmentReturn(
      std::size_t index, std::size_t instructions) const override {
    if (index >= image_.functions.size() || !target_.roles.Valid()) return {};
    const auto checks = Policy::EnvironmentReturn(target_.roles);
    CheckedSource result{};
    result.body.instructions = instructions;
    result.checked_registers = checks.general;
    result.checked_vector_low64 = checks.vector_low64;
    result.delegates_to_body = true;
    DefineChecked(result, index, {}, {});
    return result;
  }
  std::optional<CheckedSource> RenderRegionReturn(
      std::size_t index, EntryRegion&& region) const override {
    if (index >= image_.functions.size() || !target_.roles.Valid()) return {};
    const auto& fn = image_.functions[index];
    const auto [begin, end] = region.stop_statement;
    if (fn.exceptions || fn.fragmented_instructions || fn.preemptible || !fn.refusal.empty() ||
        region.stops_or_faults_only || region.stops.size() != 1 ||
        region.stops.front().kind != EntryStop::Kind::kSupervisor ||
        begin >= end || end > region.text.size()) return {};
    CheckedSource result{};
    result.body.instructions = region.instructions;
    result.body.text = std::move(region.text);
    result.incomplete_before = region.stops.front().offset;
    const auto checks = Policy::EnvironmentReturn(target_.roles);
    result.checked_registers = checks.general;
    result.checked_vector_low64 = checks.vector_low64;
    DefineChecked(result, index, region.stop_statement, {});
    return result;
  }
  std::optional<CheckedSource> RenderDispatchReturn(
      std::size_t index, GuardedDispatch&& dispatch) const override {
    if (index >= image_.functions.size() || !target_.roles.Valid() || target_.roles.link >= 32 ||
        dispatch.stops.empty() || dispatch.targets.empty()) return {};
    std::size_t previous = 0;
    for (const auto& [begin, end] : dispatch.stops) {
      if (begin < previous || begin >= end || end > dispatch.text.size()) return {};
      previous = end;
    }
    CheckedSource result{};
    result.guarded_dispatch = true;
    result.body.text = std::move(dispatch.text);
    result.body.instructions = dispatch.instructions;
    result.dependencies = std::move(dispatch.checked_dependencies);
    result.checked_registers = dispatch.checked_registers | (1u << target_.roles.link);
    result.checked_vector_low64 = dispatch.checked_vector_low64;
    DefineChecked(result, index, {}, dispatch.stops);
    if (result.body.text.empty()) return {};
    return result;
  }
  std::optional<CheckedSource> RecoverChecked(
      std::size_t index, std::span<const std::size_t> available, RecoveryEvidence* evidence) const override {
    std::optional<Failure> refusal;
    auto result = Calls().RecoverChecked(index, available, &refusal);
    if (result) DefineChecked(*result, index, {}, {});
    // A possible alias of a save can hide a later platform write until
    // the checked walk. Never import checked children from another ABI.
    else if (available.empty() && evidence && CanReadPlatformAlternative(*evidence) &&
             refusal && (refusal->reason == "platform_register_modified" ||
                         (refusal->reason == "unproven_callee" && evidence->platform_writer_candidate)))
      ReadCheckedPlatform(index, *evidence);
    return result;
  }
  std::optional<EntryRegion> RecoverEntry(std::size_t index) const override {
    return Calls().RecoverEntry(index);
  }
  std::optional<JumpRegion> RecoverJumpRegion(
      std::size_t index, std::span<const std::size_t> offsets) const override {
    return Calls().RecoverJumpRegion(index, offsets);
  }
  std::optional<OpenTailLeaf> RecoverOpenLeaf(std::size_t index, OpenImageBinding::Model model) const override {
    if (model == OpenImageBinding::Model::kRebased) {
      if (model_ != native::AddressModel::kRebased || inferred_ranges_ || !unbound_.empty()) return {};
    } else if (model_ != native::AddressModel::kFixed) return {};
    return Calls().RecoverOpenLeaf(index);
  }
  void RecoverCalledPrefixes(std::span<const VirtualAddress> targets,
                             const VisitCalledPrefix& visit, const VisitInertSpan& inert,
                             const VisitProfilePrefix& conditional,
                             const IsDirectDestination& direct) const override {
    if (targets.empty() || !unbound_.empty() || inferred_ranges_) return;
    native::CallIndex::EntryDecoder replay, combined;
    if (conditional && decoder_ && description_.profile_origin != "explicit") {
      replay = [&](Bytes word) -> std::optional<std::pair<std::string, native::Decoder>> {
        // The exploratory decoder borrows the observation list. Release
        // its lock before solving or invoking any consumer.
        std::lock_guard lock(alternative_mutex_);
        observed_.clear();
        if (!std::holds_alternative<native::Operation>(native::DecodeWord(word, 0, *decoder_))) return {};
        return ReplayDecoder(description_.profile, observed_);
      };
      combined = [&](Bytes window) -> std::optional<std::pair<std::string, native::Decoder>> {
        std::lock_guard lock(alternative_mutex_);
        observed_.clear();
        if (!native::ObserveEntryWindow(window, *decoder_)) return {};
        return ReplayDecoder(description_.profile, observed_);
      };
    }
    Calls().RecoverCalledPrefixes(linkage_.object.call_windows, targets, visit, inert, conditional,
                                  replay, direct, combined);
  }
  std::optional<ProcedurePrefix> RecoverProcedurePrefix(VirtualAddress address) const override {
    if (model_ == native::AddressModel::kSections || !unbound_.empty() || inferred_ranges_) return {};
    const auto entry = linkage_.Entry(address);
    if (!entry) return {};
    // An isolated code range, not a new image function. Reuse the normal
    // register-jump cut and its independent lowering checks. The linked PC
    // comes from the range, never from the temporary index in this view.
    const Function stub{address, Evidence::kDirectCall, {}, entry->bytes, {}};
    auto target = target_;
    target.decode = linkage_.decode;
    native::CallIndex isolated({&stub, 1}, model_, target, native::detail::Solve<Policy>, Policy::scalar);
    RecoveryEvidence evidence;
    isolated.Recover(0, nullptr, Policy::scalar.inputs, {}, &evidence);
    const auto relation = evidence.VisitCalls([](const auto&) {});
    if (!relation.jump_prefix || !evidence.summary.calls.empty() || evidence.reading_jumps.size() != 1 ||
        !evidence.reading_stops.empty() || evidence.reading_jumps.front().offset + 4 != stub.code.size() ||
        evidence.verification.open_paths.ordered_fault_steps != 1) return {};
    auto limit = relation.maximum_bias;
    if (limit) *limit = std::min(*limit, entry->maximum_slot_bias);
    return ProcedurePrefix{std::move(evidence.open_body), entry->slot, stub.code.size(),
                           evidence.reading_jumps.front(), evidence.verification.open_paths,
                           limit, entry->bias_alignment};
  }
  std::optional<GuardedDispatch> RecoverDispatch(
      std::size_t index, std::span<const std::size_t> candidates,
      std::span<const std::size_t> checked_entries,
      std::span<const DispatchProposal> additional,
      std::optional<RecoveryEvidence::JumpBoundary> tail) const override {
    return Calls().RecoverDispatch(index, candidates, checked_entries, additional, tail);
  }
  bool ValidateDispatch(const DispatchSite& request, const GuardedDispatch& body,
                        std::size_t caller, std::span<const std::size_t> candidates,
                        std::span<const std::size_t> checked,
                        std::span<const DispatchProposal> additional) const override {
    return Calls().ValidateDispatch(request, body, caller, candidates, checked, additional);
  }

 private:
  bool CanReadPlatformAlternative(const RecoveryEvidence& evidence) const {
    return !evidence.conditional_body && target_.roles.ReservesPlatform() &&
           description_.profile_origin != "explicit" && !inferred_ranges_;
  }

  native::Target PlatformTarget() const {
    auto target = target_;
    target.roles.platform_use = native::PlatformRegisterUse::kCallerSaved;
    return target;
  }

  const native::CallIndex& PlatformCalls() const {
    // The failed child may already be cached in the selected ABI. Recheck
    // the entire dependency chain under one distinct register convention,
    // using the original decoder, ranges and linkage. Never transfer facts
    // or argument observations between the two indices.
    std::call_once(initialize_platform_, [&] {
      platform_calls_.emplace(image_.functions, model_, PlatformTarget(), native::detail::Solve<Policy>,
                              Policy::scalar, image_.entry_windows, std::cref(linkage_));
    });
    return *platform_calls_;
  }

  // Independent summaries for definition replay. Never consume the
  // provisional analysis that proposed the conditional entry.
  const native::CallIndex& PlatformReplay() const {
    std::call_once(initialize_replay_, [&] {
      platform_replay_.emplace(image_.functions, model_, PlatformTarget(), native::detail::Solve<Policy>,
                               Policy::scalar, image_.entry_windows, std::cref(linkage_));
    });
    return *platform_replay_;
  }

  static bool RejectedWriter(const Failure& failure) {
    return failure.reason == "unproven_callee" &&
           (failure.rejected_external_writer || failure.stage == Stage::kCallingConvention);
  }

  static RecoveryEvidence::ConditionalBody& ProjectCheckedBody(
      std::size_t index, CheckedSource& checked, RecoveryEvidence& evidence) {
    DefineChecked(checked, index, {}, {});
    auto& view = evidence.conditional_body.emplace(RecoveryEvidence::ConditionalBody{});
    view.return_guard.emplace(checked.checked_registers, checked.checked_vector_low64);
    view.text = std::move(checked.body.text);
    return view;
  }

  const native::CallIndex::LocalDefinitionReading& LocalReplay() const {
    std::call_once(initialize_local_replay_, [&] { local_replay_.emplace(Calls()); });
    return *local_replay_;
  }

  void ReadLocalDefinition(std::size_t index, RecoveryEvidence& evidence) const {
    std::vector<std::size_t> targets;
    auto result = local_reading_->Recover(index, image_.data_windows, &targets);
    if (auto* source = std::get_if<Source>(&result)) {
      DefineFunction(*source, index);
      auto& view = evidence.conditional_body.emplace(RecoveryEvidence::ConditionalBody{});
      view.requires_local_definitions = true;
      view.text = std::move(source->text);
      if (!inferred_ranges_ && !targets.empty())
        view.candidate_calls.emplace(std::string(description_.profile), std::move(targets));
      return;
    }
    const auto& failure = std::get<Failure>(result);
    if (!failure.RejectedRegisterRestore() && !RejectedWriter(failure)) return;
    if (auto checked = local_reading_->RecoverChecked(index, &targets)) {
      auto& view = ProjectCheckedBody(index, *checked, evidence);
      view.requires_local_definitions = true;
      if (inferred_ranges_ || !checked->dependencies.empty() || targets.empty()) return;
      std::vector<std::size_t> replay;
      auto independent = LocalReplay().RecoverChecked(index, &replay);
      if (replay == targets)
        VerifyCheckedBody(index, *checked, independent, std::string(description_.profile), std::move(replay), view);
    }
  }

  void ReadCheckedPlatform(std::size_t index, RecoveryEvidence& evidence) const {
    const auto& calls = PlatformCalls();
    auto checked = calls.RecoverChecked(index);
    if (!checked) return;
    auto& view = ProjectCheckedBody(index, *checked, evidence);
    view.caller_saved_platform_register = target_.roles.platform;
    if (platform_suffix_.empty() || !unbound_.empty() || inferred_ranges_ ||
        !checked->dependencies.empty()) return;
    std::vector<std::size_t> targets;
    auto independent = evidence.summary.calls.empty()
        ? calls.RecoverCheckedLeaf(index)
        : PlatformReplay().RecoverChecked(index, {}, nullptr, &targets);
    if (targets.empty() != evidence.summary.calls.empty()) return;
    VerifyCheckedBody(index, *checked, independent, PlatformProfile(), std::move(targets), view);
  }

  static void VerifyCheckedBody(std::size_t index, const CheckedSource& checked,
                                std::optional<CheckedSource>& independent, std::string profile,
                                std::vector<std::size_t> targets, RecoveryEvidence::ConditionalBody& view) {
    if (!independent || independent->checked_registers != checked.checked_registers ||
        !independent->dependencies.empty() ||
        independent->checked_vector_low64 != checked.checked_vector_low64 ||
        independent->body.instructions != checked.body.instructions) return;
    DefineChecked(*independent, index, {}, {});
    if (view.text.empty() || independent->body.text != view.text) return;
    if (targets.empty())
      view.return_guard->verified_leaf_profile = std::move(profile);
    else
      view.return_guard->replayed_calls.emplace(std::move(profile), std::move(targets));
  }

  std::string PlatformProfile() const {
    std::string profile(description_.profile);
    profile += platform_suffix_;
    return profile;
  }

  void VerifyProfileLeaf(std::size_t index, const native::Target& target, std::string profile,
                         std::size_t instructions, RecoveryEvidence::ConditionalBody& view) const {
    if (!unbound_.empty() || inferred_ranges_) return;
    if (auto leaf = Calls().RecoverIndependentLeaf(index, target); leaf && leaf->instructions == instructions) {
      DefineFunction(*leaf, index);
      if (leaf->text != view.text) return;
      view.verified_leaf_profile = std::move(profile);
      // Keep the original image's ownership index. Replay the exact ISA
      // and register roles, including profiles that only change the ABI.
      if (model_ == native::AddressModel::kRebased) {
        if (auto machine = Calls().RecoverOpenLeaf(index, target))
          view.profile_machine_leaf = std::make_shared<const OpenTailLeaf>(std::move(*machine));
      }
    }
  }

  void ReadPlatformAlternative(std::size_t index, const Failure& primary, RecoveryEvidence& evidence) const {
    std::vector<std::size_t> targets;
    auto result = PlatformCalls().Recover(index, nullptr, Policy::scalar.inputs, image_.data_windows,
                                          nullptr, &targets);
    if (auto* source = std::get_if<Source>(&result)) {
      DefineFunction(*source, index);
      auto& view = evidence.conditional_body.emplace(RecoveryEvidence::ConditionalBody{});
      view.caller_saved_platform_register = target_.roles.platform;
      view.text = std::move(source->text);
      view.fragment = false;
      if (platform_suffix_.empty() || !unbound_.empty() || inferred_ranges_) return;
      if (!targets.empty())
        view.candidate_calls.emplace(PlatformProfile(), std::move(targets));
      else if (evidence.summary.calls.empty())
        VerifyProfileLeaf(index, PlatformTarget(), PlatformProfile(), source->instructions, view);
    } else {
      const auto& failure = std::get<Failure>(result);
      if (failure.RejectedRegisterRestore()) {
        ReadCheckedPlatform(index, evidence);
      } else if (RejectedWriter(failure)) {
        // A writer may have been bound only after relaxing the platform
        // rule. If both walks reached it, prefer a primary checked body.
        if (primary.reason == "platform_register_modified")
          ReadCheckedPlatform(index, evidence);
        else
          evidence.platform_writer_candidate = true;
      }
    }
  }

  void ReadAlternative(std::size_t index, RecoveryEvidence& evidence) const {
    // Keep the same physical ranges but solve from scratch. In particular,
    // never reuse primary call summaries or publish alternate ABI facts.
    std::lock_guard lock(alternative_mutex_);
    observed_.clear();
    if (!alternate_calls_) {
      auto target = target_;
      if (decoder_) target.decode = *decoder_;
      const auto functions = unbound_.empty() ? std::span<const Function>(image_.functions) : unbound_;
      native::CallIndex::ProcedureLookup procedures;
      // Only independently validated linker stubs can name a procedure.
      if (unbound_.empty() || inferred_ranges_) procedures = std::cref(linkage_);
      alternate_calls_.emplace(functions, model_, target, native::detail::Solve<Policy>,
                               Policy::scalar, image_.entry_windows, std::move(procedures));
    }
    RecoveryEvidence local;
    auto body = alternate_calls_->Recover(index, nullptr, Policy::scalar.inputs, image_.data_windows, &local);
    if (observed_.empty() && unbound_.empty()) return;
    if (!observed_.empty() && unbound_.empty())
      evidence.extension_refusal = local.verification.refusal;
    const bool unverified = !unbound_.empty() && !inferred_ranges_;
    if (auto* source = std::get_if<Source>(&body)) {
      DefineFunction(*source, index);
      auto& view = evidence.conditional_body.emplace(observed_, std::move(source->text), false,
                                                     unverified, inferred_ranges_);
      if (!local.verification.closed || !local.summary.calls.empty()) return;
      auto replay = ReplayDecoder(description_.profile, observed_);
      if (!replay) return;
      auto target = target_;
      target.decode = std::move(replay->second);
      VerifyProfileLeaf(index, target, std::move(replay->first), source->instructions, view);
    } else if (!local.reading.empty()) {
      // Compose assumptions only within this decode. The original evidence
      // may refer to different instruction boundaries and renderer spans.
      const auto blocker = !observed_.empty() && unbound_.empty() && !inferred_ranges_ &&
                           local.verification.refusal
          ? DescribeUnboundCall(*local.verification.refusal, local.summary) : std::nullopt;
      if (description_.module && unbound_.empty() && index < image_.functions.size()) {
        ProjectTerminalCall(*this, *description_.module, image_.functions[index], local,
                            *alternate_calls_);
        if (local.conditional_body) {
          local.conditional_body->extensions = observed_;
          local.conditional_body->call_blocker = blocker;
          evidence.conditional_body = std::move(local.conditional_body);
          return;
        }
      }
      const auto& summary = local.summary;
      const bool fragment = summary.reading_environment_boundary ||
          summary.incomplete_continuation || local.reading_window;
      auto& view = evidence.conditional_body.emplace(observed_, std::move(local.reading), fragment,
                                                     unverified, inferred_ranges_);
      PreserveReadingBoundaries(view, local);
      view.environment_boundary = summary.reading_environment_boundary;
      view.incomplete_continuation = summary.incomplete_continuation;
      view.no_local_exit = summary.reading_no_local_exit;
      view.addresses = std::move(local.reading_addresses);
      view.calls = std::move(local.summary.calls);
      view.call_blocker = blocker;
      view.target_base_loads = std::move(local.summary.target_base_loads);
      view.target_base_selections = std::move(local.summary.target_base_selections);
      view.inputs = std::move(local.reading_inputs);
      view.positions = std::move(local.reading_positions);
    }
  }
  const native::CallIndex& Calls() const {
    std::call_once(initialize_, [&] {
      calls_.emplace(image_.functions, model_, target_,
                     native::detail::Solve<Policy>, Policy::scalar, image_.entry_windows,
                     std::cref(linkage_));
    });
    return *calls_;
  }
  const Image& image_;
  const Description description_;
  const native::Target target_;
  const native::AddressModel model_;
  const Linkage& linkage_;
  const std::optional<native::Decoder> decoder_;
  std::vector<std::string_view>& observed_;
  const std::span<const Function> unbound_;
  const bool inferred_ranges_;
  const std::string_view platform_suffix_;
  mutable std::mutex alternative_mutex_;
  mutable std::optional<native::CallIndex> alternate_calls_;
  mutable std::once_flag initialize_platform_;
  mutable std::optional<native::CallIndex> platform_calls_;
  mutable std::once_flag initialize_replay_;
  mutable std::optional<native::CallIndex> platform_replay_;
  mutable std::once_flag initialize_local_;
  mutable std::optional<native::CallIndex::LocalDefinitionReading> local_reading_;
  mutable std::once_flag initialize_local_replay_;
  mutable std::optional<native::CallIndex::LocalDefinitionReading> local_replay_;
  mutable std::once_flag initialize_;
  mutable TerminalChains terminal_chains_;
  mutable std::optional<native::CallIndex> calls_;
};
class ElfFactory final : public FrontendFactory {
 public:
  std::string_view Format() const override { return "elf"; }
  VisitResult Visit(Bytes input, const Visitor& visitor,
                    std::string_view profile) const override {
    auto parsed = elf::Parse(input);
    if (const auto* error = std::get_if<elf::Error>(&parsed))
      return Failure{0, error->reason, Stage::kFormat};
    auto& object = std::get<elf::Object>(parsed);
    if (object.image.architecture != Architecture::kArm64)
      return Failure{0, "unsupported_machine", Stage::kFormat};
    std::string_view origin = "explicit";
    if (profile.empty()) {
      origin = "default";
      profile = "arm64";
      if (object.bti_compatible || object.return_address_signing) {
        origin = "elf_gnu_property";
        if (object.bti_compatible)
          profile = object.return_address_signing ? "arm64+bti+pauth" : "arm64+bti";
        else
          profile = "arm64+pauth";
      }
    }
    auto isa = profile;
    const bool linux_profile = isa.starts_with("linux-arm64");
    if (linux_profile) isa.remove_prefix(6);
    // This is a caller-supplied ABI contract, independent of ISA extensions.
    constexpr std::string_view scratch = "+x18-scratch";
    const bool caller_saved_platform = isa.ends_with(scratch);
    if (caller_saved_platform) isa.remove_suffix(scratch.size());
    const auto decode = arm64::SelectDecoder(isa);
    if (!decode) return Failure{0, "unsupported_profile", Stage::kFormat};
    auto roles = arm64::kRegisters;
    if (caller_saved_platform) roles.platform_use = native::PlatformRegisterUse::kCallerSaved;
    roles.entry_stack_alignment = abi::Aapcs64::entry_stack_alignment;
    const native::Target target{*decode, roles, arm64::Render,
                                object.image.data_order,
                                linux_profile ? abi::linux_arm64 : native::EnvironmentConvention{}};
    const auto model =
        object.kind == elf::Kind::kExecutable ? native::AddressModel::kFixed
        : object.kind == elf::Kind::kShared   ? native::AddressModel::kRebased
                                              : native::AddressModel::kSections;
    std::vector<std::string_view> observed;
    std::optional<native::Decoder> reading;
    if (origin != "explicit") reading = arm64::ReadingDecoder(observed);
    bool inferred_ranges = false;
    if (!object.code_windows.empty()) {
      object.image.functions = native::DiscoverFunctions(
          object.code_windows, object.entry, target, model);
      if (object.image.functions.empty() && reading && object.unbound_functions.empty()) {
        auto discovery = target;
        discovery.decode = *reading;
        auto ranges = native::DiscoverFunctions(object.code_windows, object.entry, discovery, model);
        if (!ranges.empty() && !observed.empty()) {
          inferred_ranges = true;
          object.unbound_functions = std::move(ranges);
          for (const auto& range : object.unbound_functions) {
            auto& refused = object.image.functions.emplace_back();
            refused.start = range.start;
            refused.evidence = range.evidence;
            refused.refusal = "inferred_instruction_set";
          }
        }
      }
    }
    const auto prior_count = object.image.functions.size();
    std::vector<CodeWindow> windows;
    windows.reserve(object.symbol_windows.size());
    for (const auto& candidate : object.symbol_windows) windows.push_back(candidate.window);
    const auto ranges = native::DiscoverDeclaredRanges(windows, object.image.functions,
                                                        object.executable_sections, target, model);
    for (auto kind : {Evidence::kSymbolControlFlow, Evidence::kDynamicControlFlow,
                      Evidence::kArrayControlFlow, Evidence::kResolverControlFlow})
      for (const auto& range : ranges) {
        auto& candidate = object.symbol_windows[range.window];
        auto& entry = candidate.declaration;
        if (entry.evidence != kind) continue;
        entry.code = candidate.window.bytes.first(range.bytes);
        entry.fragmented_instructions = range.fragmented_instructions;
        object.image.functions.push_back(std::move(entry));
      }
    object.symbol_windows.clear();
    auto callees = native::DiscoverCalledFunctions(object.call_windows, object.image.functions, target, model);
    for (auto& callee : callees) object.image.functions.push_back(std::move(callee));
    // Keep the immutable disjoint windows for isolated, non-binding reads.
    // PLT declarations describe linker code only. An explicit profile
    // remains authoritative for both the body and the stub.
    const bool signed_slots = object.module && object.module->signed_procedure_slots;
    std::optional<native::Decoder> stub_decoder;
    if (object.HasProcedureSlots() && origin != "explicit" &&
        (signed_slots || object.bti_plt)) {
      const bool landing = object.bti_plt || object.bti_compatible;
      stub_decoder = arm64::SelectDecoder(signed_slots
          ? (landing ? "arm64+bti+pauth" : "arm64+pauth") : "arm64+bti");
    }
    struct Linkage {
      const elf::Object& object;
      const native::Decoder& decode;
      bool signed_slots;
      native::CallIndex::Procedure Lookup(std::uint64_t slot) const {
        if (const auto* imported = object.ProcedureSlot(slot)) return imported;
        const auto& definitions = object.procedure_definitions;
        const auto it = std::ranges::lower_bound(definitions, slot, {},
            [](const auto& d) { return d.destination.value; });
        if (it != definitions.end() && it->destination.value == slot) return &*it;
        const auto& slots = object.resolver_slots;
        const auto resolver = std::ranges::lower_bound(slots, slot, {},
            [](const auto& d) { return d.destination.value; });
        if (resolver != slots.end() && resolver->destination.value == slot) return &*resolver;
        return {};
      }
      struct Stub {
        Bytes bytes;
        VirtualAddress slot;
        native::CallIndex::Procedure declaration;
        std::uint64_t maximum_slot_bias;
        unsigned bias_alignment;
      };
      std::optional<Stub> Entry(VirtualAddress address) const {
        if (!object.HasProcedureSlots()) return {};
        const auto code = object.CodeAt(address.value);
        const auto entry = abi::DecodeProcedureLinkage(code, address.value, decode, signed_slots);
        if (!entry) return {};
        const auto declaration = Lookup(entry->slot);
        if (!std::visit([](auto* symbol) { return symbol != nullptr; }, declaration)) return {};
        // The ADRP page and all eight bytes of the linked slot must
        // translate by the same bias as the instruction addresses.
        if (entry->slot > UINT64_MAX - 7) return {};
        return Stub{code.first(entry->bytes), {entry->slot}, declaration, UINT64_MAX - 7 - entry->slot, 4096};
      }
      native::CallIndex::Procedure operator()(VirtualAddress address) const {
        const auto stub = Entry(address);
        return stub ? stub->declaration : native::CallIndex::Procedure{};
      }
      auto InitialCodeSlots(VirtualAddress base, unsigned stride, std::uint64_t upper) const {
        return object.InitialCodeSlots(base, stride, upper);
      }
    };
    const Linkage linkage{object, stub_decoder ? *stub_decoder : target.decode, signed_slots};
    const NativeBackend<abi::Aapcs64, arm64::DefineFunction, arm64::DefineChecked,
                        arm64::DefineReturnView, arm64::DefineOpenReturnObserver, arm64::ReplayDecoder, Linkage> backend(
        object.image,
        {Format(), "arm64",
         !object.code_windows.empty() ? "entry_control_flow" :
         object.image.functions.size() != prior_count ? "symbols_and_control_flow" : "sized_function_symbols",
         profile, 64, static_cast<unsigned>(object.kind),
         object.image.data_order, object.entry, object.module ? &*object.module : nullptr, origin},
        target, model, linkage, std::move(reading), observed, object.unbound_functions, inferred_ranges, scratch);
    return visitor(backend);
  }
};
}  // namespace
const FrontendFactory* SelectFrontend(Bytes input) {
  static const ElfFactory factory;
  return elf::Matches(input) ? &factory : nullptr;
}
}  // namespace abcd::artifact

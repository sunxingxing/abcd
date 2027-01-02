// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <functional>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <tuple>
#include <utility>

#include "abcd/artifact/frontend.h"

namespace abcd::artifact {
// The index borrows one consumer visit. Each lookup borrows a provider
// only while scanning it. Results carry coordinates, never a binding.
class FunctionImports {
 public:
  // Outside the direct dependencies, only report same-name observations
  // for unversioned requests. They cannot satisfy a named version need.
  enum class Requirement { kVersioned, kUnversioned, kOutsideDependencies };
  struct Reference {
    std::uint64_t import_index, definition_index;
    std::size_t function;
    VirtualAddress address;
    bool weak, non_default, via_procedure_slot;
  };
  // The loader invokes the resolver. Its result has no static coordinate.
  struct ResolverDeclaration {
    std::uint64_t import_index, definition_index;
    VirtualAddress resolver;
    std::optional<std::size_t> resolver_function;
    bool weak, non_default, via_procedure_slot;
  };
  explicit FunctionImports(const Backend& consumer);
  std::vector<Reference> Match(const Backend& provider, Requirement requirement) const;
  std::vector<ResolverDeclaration> MatchResolvers(const Backend& provider, Requirement requirement) const;

 private:
  using Requests = std::span<const UndefinedSymbol* const>;
  const ModuleInfo* CompatibleModule(const Backend& provider, Requirement requirement) const;
  Requests Find(const ModuleInfo& module, const VersionedSymbol& symbol,
                Requirement requirement) const;
  Requests Unversioned(std::string_view name) const;
  using Key = std::tuple<std::string_view, std::string_view, std::string_view>;
  Description consumer_;
  std::set<std::string_view> needed_;
  std::map<std::string_view, std::vector<const UndefinedSymbol*>> unversioned_;
  std::map<Key, std::vector<const UndefinedSymbol*>> requests_;
};

// One export, immutable image and explicit profile. A complete definition
// becomes visible only when a successful root needs its entire closure.
class ProfileDependencies {
 public:
  // Called synchronously once per directly refused definition. Evidence
  // is borrowed only for this call, including when a child is a later root.
  using OnRefusal = std::function<void(std::size_t, const RecoveryEvidence&)>;
  explicit ProfileDependencies(const Backend& backend, DefinitionBinding binding = DefinitionBinding::kSelected,
                               OnRefusal refused = {})
      : backend_(backend), binding_(binding), refused_(std::move(refused)) {}
  bool Add(std::string_view profile, std::span<const std::size_t> targets);
  bool AddCall(std::size_t id, const RecoveryEvidence::ConditionalBody::Calls& candidate,
               std::string_view text);
  std::string_view Profile() const { return profile_; }
  std::span<const std::size_t> Used() const { return used_; }
  const ProfileDefinition& Definition(std::size_t id) const { return nodes_.at(id).definition; }
  // Only owned, enrolled definitions may outlive the backend visit.
  std::map<std::size_t, ProfileDefinition> ReleaseUsed() &&;

 private:
  struct Node {
    ProfileDefinition definition;
    enum State { kActive, kClosed, kRejected } state = kActive;
    std::size_t slot = 0;
    bool used = false;
  };
  bool Close(std::size_t id);
  const Backend& backend_;
  const DefinitionBinding binding_;
  OnRefusal refused_;
  std::string profile_;
  std::map<std::size_t, Node> nodes_;
  std::vector<std::size_t> used_;
};

// A physical cross-reference for reading only. The backend, definition
// and returned version all belong to the same immutable image visit.
class ProcedureEntries {
 public:
  struct Entry {
    std::size_t function;
    const VersionedSymbol* version;
  };
  explicit ProcedureEntries(const Backend& backend) : backend_(backend) {}
  std::optional<Entry> Find(const ProcedureDefinition& definition);
  // Image implementation only. This does not resolve runtime interposition.
  std::optional<std::size_t> FindPreemptible(const ReadingCall& call);
  struct InitialPointer {
    VirtualAddress target;
    std::optional<CodeLocation> location;
  };
  // Initial contents only. A runtime load may yield a different target.
  std::optional<InitialPointer> FindInitialPointer(VirtualAddress slot);
  // Cached physical containment only. An entry is not a binding.
  std::optional<CodeLocation> Locate(VirtualAddress address);

 private:
  const Backend& backend_;
  std::map<std::uint64_t, std::optional<CodeLocation>> locations_;
  std::map<std::uint64_t, std::optional<InitialPointer>> initial_;
};

// A non-indexed jump can be compared with physical entries after the
// prefix stops. A choice borrows its inputs by ID from this region only.
struct EntryJumpPlan {
  struct Target {
    std::uint64_t address, alignment;
    std::size_t function;
  };
  struct Choice {
    std::uint32_t source;
    std::optional<Target> target;  // Absent for a merge.
  };
  struct Site {
    std::size_t stop;
    std::variant<Target, std::uint32_t> destination;
  };
  std::vector<Choice> order;
  std::vector<Site> sites;
  static EntryJumpPlan From(const Function&, std::size_t owner, const EntryRegion&,
                            const ModuleInfo*, ProcedureEntries&);
};

// Export-local dependency schedule. Only previously rejected exact local
// callers participate. Never publish these adapters as image-wide summaries.
class CheckedContinuations {
 public:
  CheckedContinuations() = default;
  CheckedContinuations(const CheckedContinuations&) = delete;
  CheckedContinuations& operator=(const CheckedContinuations&) = delete;

  // Before Prepare, the last observation of an entry replaces every
  // earlier role. Changes after publication require a fresh schedule.
  bool Observe(std::size_t caller, const CallSummary& summary);
  // Register only after the exporter has written the independent guard.
  void ObserveChecked(std::size_t id);
  void ObserveBody(std::size_t id, const SemanticVerification& verification, const Source& source) {
    if (!RequireCollecting()) return;
    WithdrawChecked(id);
    Withdraw(requests_, id);
    if (verification.closed && verification.environment_return_candidate && source.instructions)
      environment_.insert_or_assign(id, source.instructions);
    else
      Withdraw(environment_, id);
  }
  using Emit = std::function<bool(std::size_t, const CheckedSource&)>;
  // Freeze exact dependencies before dispatch discovers its checked arms.
  void AwaitDispatch(std::size_t id) {
    if (!RequireCollecting()) return;
    WithdrawChecked(id);
    Withdraw(environment_, id);
    auto& request = requests_[id];
    request.callees.clear();
    request.pending = 1;
  }
  // The backend outlives publication within the same image visit. Only
  // this frozen first phase may supply dependencies to peer dispatches.
  bool Prepare(const Backend&, const Emit&);
  std::span<const std::size_t> DispatchEntries() const & {
    return phase_ == Phase::kPrepared ? std::span<const std::size_t>(checked_) : std::span<const std::size_t>{};
  }
  std::span<const std::size_t> DispatchEntries() const && = delete;
  bool Finish(const Emit&, std::span<const std::size_t> published) &&;

 private:
  enum class Phase { kCollecting, kPublishing, kPrepared, kConsumed };
  Phase phase_ = Phase::kCollecting;
  bool RequireCollecting() {
    if (phase_ == Phase::kCollecting) return true;
    phase_ = Phase::kConsumed;
    return false;
  }
  // The exporter normally visits increasing IDs. Avoid a map lookup
  // when the entry cannot have a previous observation.
  static void Withdraw(auto& entries, std::size_t id) {
    if (!entries.empty() && entries.rbegin()->first >= id) entries.erase(id);
  }
  void WithdrawChecked(std::size_t id);
  const Backend* backend_ = nullptr;
  std::vector<std::size_t> checked_;
  bool Drain(const Emit&, std::vector<std::size_t>&, bool preparing);
  struct Request {
    std::vector<std::size_t> callees;
    std::vector<std::size_t> users;
    std::size_t pending = 0;
  };
  std::map<std::size_t, Request> requests_;
  // Instructions only, never a second copy of the callee body.
  std::map<std::size_t, std::size_t> environment_;
};

// Image-local, advisory effects of entering a known callee. A physical
// request is not proof of execution, success or a valid continuation.
// Operands and return relations stay in their original entry coordinate
// system. An absent record never proves absence of a memory effect.
class MappingEffects {
 public:
  enum class Scope { kFunction, kEntryRegion };
  struct Actions {
    Scope scope;
    bool map = false;
    bool unmap = false;
  };

  void Observe(std::size_t function, Scope scope, std::span<const MappingRequest> requests) {
    if (requests.empty()) {
      if (!by_entry_.empty() && by_entry_.rbegin()->first >= function) by_entry_.erase(function);
      return;
    }
    Actions actions{scope};
    for (const auto& request : requests) {
      if (request.action == MappingRequest::Action::kMap) actions.map = true;
      if (request.action == MappingRequest::Action::kUnmap) actions.unmap = true;
    }
    by_entry_.insert_or_assign(function, actions);
  }

  // Only the original projection can identify a local implementation.
  // Candidate tables and first-hop addresses are not sufficient.
  template<class Visitor>
  void Visit(std::span<const ReadingCallPosition> positions, Visitor&& visit) const {
    if (by_entry_.empty()) return;
    for (const auto& site : positions) {
      if (site.local_entry == SIZE_MAX) continue;
      const auto it = by_entry_.find(site.local_entry);
      if (it != by_entry_.end()) visit(site, it->second);
    }
  }

 private:
  std::map<std::size_t, Actions> by_entry_;
};

// Serialization vocabulary only. No callable facts flow back from the report.
struct BindingDescription {
  std::string_view source, owner, resolution, evidence, implementation, linkage;
  bool conflicting = false;
};
BindingDescription DescribeBinding(const ReadingCall& call);
// Index in this summary only. The static label describes the missing
// implementation proof, never a runtime binding.
struct UnboundCallSite {
  std::size_t call_index;
  std::string_view binding;
};
std::optional<UnboundCallSite> DescribeUnboundCall(const Failure&, const CallSummary&);

// Borrow one image's immutable route and action arrays together. A table
// proves metadata only, not the post-unwind state or executable handler.
struct ReadingRoutes {
  std::span<const ExceptionRoute> routes;
  std::span<const ExceptionAction> actions;
  const ExceptionLayout* candidate = nullptr;
  std::span<const FrameRow> frames{};

  static std::optional<ReadingRoutes> From(const ExceptionTable* table) {
    if (!table) return {};
    if (table->verified) return ReadingRoutes{table->routes, table->actions, nullptr, table->frames};
    if (const auto* layout = table->candidate.get())
      return ReadingRoutes{layout->routes, layout->actions, layout, table->frames};
    return {};
  }

  // Look up one rejected site even when no reading view is available.
  const ExceptionRoute* Find(std::size_t offset) const;

  // Only ordinary calls have a local return address. Null denotes a gap.
  void Visit(std::span<const ReadingCall> calls,
             const std::function<void(std::size_t, const ExceptionRoute*)>& visit) const;
  // Independent half-open intervals. A frame rule can cover a gap in
  // the language table and does not prove the incoming register state.
  void VisitWithFrames(std::span<const ReadingCall> calls,
                       const std::function<void(std::size_t, const ExceptionRoute*, const FrameRow*)>& visit) const;
};

// Fold only adapters emitted into one immutable fixed-image dispatcher.
// A miss is a handoff, not another module. A dispatchable entry without
// an interaction proof invalidates composition even if no trial visits it.
class RedirectComposition {
 public:
  bool Include(const RecoveryEvidence::OpenRelation& relation, std::size_t sites) {
    if (!relation.dispatch) return false;
    ++entries_;
    chainable_ &= relation.CanChain();
    if (relation.modular && !relation.maximum_bias && sites) {
      ++modules_;
      requests_ += sites;
    }
    return true;
  }
  // Tail-only leaves are never redirect destinations. A missing service
  // interface causes a miss before execution, not a synthetic reply.
  void IncludeTailLeaf(const OpenTailLeaf& leaf) {
    const auto& paths = leaf.paths;
    leaves_verified_ &= !leaf.body.empty() && paths.CoversLeaf() &&
                        leaf.requires_supervisor == (paths.supervisor_sites != 0);
    supervisor_sites_ += paths.supervisor_sites;
  }
  bool CoversTails() const { return CoversRedirects() && leaves_verified_; }
  std::size_t SupervisorSites() const { return supervisor_sites_; }
  std::size_t Entries() const { return entries_; }
  bool Chainable() const { return entries_ && chainable_; }
  bool CoversRedirects() const { return Chainable() && modules_ == entries_; }
  std::size_t Requests() const { return requests_; }

 private:
  std::size_t entries_ = 0, modules_ = 0, requests_ = 0;
  bool chainable_ = true, leaves_verified_ = true;
  std::size_t supervisor_sites_ = 0;
};

// A file table suggests guard arms, never a resolved target. The prefix
// identifies the first request only. Later requests must test the register too.
bool IsOpenTableCall(const CallSummary& summary, const EntryStop& stop);

// Candidates may come from a prefix. Only a separately recovered body
// testing this same dynamic request on every visit can use them.
struct DispatchSite {
  std::size_t offset;
  unsigned target_register;

  bool tail = false;

  // Nominate a jump for guarded decoding only. The backend independently
  // checks its instruction, frame and each candidate before forwarding.
  std::optional<RecoveryEvidence::JumpBoundary> TailBoundary() const {
    if (!tail) return {};
    return RecoveryEvidence::JumpBoundary{offset, target_register};
  }

  // Local request shape only. Publication also requires Backend::ValidateDispatch.
  bool Accepts(const GuardedDispatch& body) const {
    return tail == body.tail && !body.exhaustive && body.offset == offset && body.target_register == target_register;
  }
};

// Index into the same immutable summary. A prefix ends at its first transfer
// and says nothing about subsequent visits to that instruction.
struct CallbackSite {
  // A jump-only prefix has no entry in the closed call summary.
  std::optional<std::size_t> index;
  unsigned argument;
  // Both normal scopes cover all visits. Only the second proves no
  // preceding normal resumption can reach this particular request.
  enum class Scope { kNormal, kBeforeResumption, kPrefix, kPreservedFrame, kIsolatedFrame };
  Scope scope;
  std::string_view OriginScope() const {
    if (scope == Scope::kPrefix) return "entry_prefix";
    if (scope == Scope::kPreservedFrame) return "preserved_caller_frame";
    if (scope == Scope::kIsolatedFrame) return "isolated_caller_frame";
    return "abi_normal_paths";
  }
  DispatchSite request;
};
std::optional<CallbackSite> BindJumpCallback(const CallSummary& summary, const Failure& failure,
                                             std::span<const EntryStop> stops);
std::optional<CallbackSite> BindCallbackSite(const CallSummary& summary, const Failure& failure,
                                             std::span<const EntryStop> stops,
                                             std::optional<FrameCallbackCandidate> frame_candidate);
}  // namespace abcd::artifact

// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <functional>
#include <map>
#include <optional>
#include <span>

#include "abcd/artifact/frontend.h"

namespace abcd::artifact {
// Export-local dependency schedule. Only previously rejected exact local
// callers participate. Never publish these adapters as image-wide summaries.
class CheckedContinuations {
 public:
  // Re-observing a caller replaces or withdraws its pending request.
  bool Observe(std::size_t caller, const CallSummary& summary);
  void ObserveBody(std::size_t id, const SemanticVerification& verification, const Source& source) {
    if (verification.closed && verification.environment_return_candidate)
      environment_.emplace(id, source.instructions);
  }
  using Emit = std::function<bool(std::size_t, const CheckedSource&)>;
  // Freeze exact dependencies before dispatch discovers its checked arms.
  void AwaitDispatch(std::size_t id) { requests_[id].pending = 1; }
  bool Prepare(const Backend&, std::vector<std::size_t>& checked, const Emit&);
  bool Finish(const Backend&, std::vector<std::size_t>& checked, const Emit&,
              std::span<const std::size_t> published) &&;

 private:
  bool Drain(const Backend&, std::vector<std::size_t>&, const Emit&,
             std::vector<std::size_t>&, std::size_t initial);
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
    if (requests.empty()) return;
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

// Borrow one image's immutable route and action arrays together. A table
// proves metadata only, not the post-unwind state or executable handler.
struct ReadingRoutes {
  std::span<const ExceptionRoute> routes;
  std::span<const ExceptionAction> actions;
  const ExceptionLayout* candidate = nullptr;

  static std::optional<ReadingRoutes> From(const ExceptionTable* table) {
    if (!table) return {};
    if (table->verified) return ReadingRoutes{table->routes, table->actions};
    if (const auto* layout = table->candidate.get())
      return ReadingRoutes{layout->routes, layout->actions, layout};
    return {};
  }

  // Look up one rejected site even when no reading view is available.
  const ExceptionRoute* Find(std::size_t offset) const;

  // Only ordinary calls have a local return address. Null denotes a gap.
  void Visit(std::span<const ReadingCall> calls,
             const std::function<void(std::size_t, const ExceptionRoute*)>& visit) const;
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

  bool Accepts(const GuardedDispatch& body) const {
    return tail == body.tail && !body.exhaustive && body.offset == offset && body.target_register == target_register;
  }
};

// Index into the same immutable summary. A prefix ends at its first transfer
// and says nothing about subsequent visits to that instruction.
struct CallbackSite {
  std::size_t index;
  unsigned argument;
  enum class Scope { kNormal, kPrefix, kPreservedFrame, kIsolatedFrame };
  Scope scope;
  std::string_view OriginScope() const {
    if (scope == Scope::kPrefix) return "entry_prefix";
    if (scope == Scope::kPreservedFrame) return "preserved_caller_frame";
    if (scope == Scope::kIsolatedFrame) return "isolated_caller_frame";
    return "abi_normal_paths";
  }
  DispatchSite request;
};
std::optional<CallbackSite> BindCallbackSite(const CallSummary& summary, const Failure& failure,
                                             std::span<const EntryStop> stops,
                                             std::optional<FrameCallbackCandidate> frame_candidate);
}  // namespace abcd::artifact

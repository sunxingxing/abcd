// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0
#ifndef ABCD_SOURCE_FLOW_TRAVERSAL_H_
#define ABCD_SOURCE_FLOW_TRAVERSAL_H_

#include "recovery_flow.h"
#include "tree_checks.h"
#include <algorithm>
#include <array>
#include <cstdint>
#include <memory_resource>
#include <optional>
#include <span>
#include <vector>

namespace abcd::source {
// The completion solver borrows no event pointers. Keep the dispatch data
// contiguous and leave property sites, scope ownership, effect details and
// exception payloads in RecoveryFlow. Edge IDs still index all guard tables.
class FlowTraversal {
 public:
  struct Route {
    FlowLink id;
    FlowPoint to;
    FlowCompletion completion;
    bool operator==(const Route&) const = default;
  };
  // Patch rows retain a reverse comparison cursor, since Event::first
  // must keep their sparse ordinal during the next builder invocation.
  struct Patch { std::uint32_t offset, cursor; };
  enum class CommitRoute : std::uint8_t { kNone, kFirst, kSecond, kLists };
  struct Event {
    std::uint32_t first;
    FlowOptionalId<ExprId> expression;
    FlowEventKind kind;
    bool resume_blocked : 1;
    bool active_commit : 1;
    bool nonthrowing_bind : 1;
    bool demand : 1;
    bool patched : 1;
    bool result_user : 1;
    bool constant_kinds : 1;
    bool initialized_read : 1;
    CommitRoute commit;
    // Candidate-local negative filters, even on an exact CSR replay.
    // Only a sole route in a complete graph can use a positive bit
    // without resolving the specific physical edge.
    std::uint8_t inputs : 1;
    std::uint8_t initializers : 1;
    std::uint8_t callbacks : 1;
    std::uint8_t missing : 5;
    bool HasDirectCommit() const { return commit == CommitRoute::kFirst || commit == CommitRoute::kSecond; }
  };
  // A replay belongs to one builder invocation. Link emits edges in reverse
  // adjacency order. Compare there, while both endpoints are already hot.
  // Cursor state is initialized by the first link of each row, so abandoning
  // a proposal partway through cannot poison the next comparison.
  class Replay {
   public:
    Replay(FlowTraversal& index, const RecoveryFlow& flow)
        : index_(index), flow_(flow) {
      // Link borrows the previous cursors. Retire the public proof before
      // the first write, including candidates abandoned before Seal.
      index_.RetirePublication();
      revision_ = index_.ProofRevision();
    }
    ~Replay() {
      // Link never writes a route, patch boundary or patch ordinal. A
      // future builder resets each comparison cursor on its first edge.
      if (!finished_ && revision_ == index_.ProofRevision()) index_.ClearSubscriptions();
    }
    bool HasBase() const { return !index_.offsets_.empty(); }
    Replay(const Replay&) = delete;
    Replay& operator=(const Replay&) = delete;
    void Link(FlowPoint from, FlowPoint to, FlowCompletion completion,
              FlowLink id, FlowLink previous) {
      RequireTree(revision_ == index_.ProofRevision(), TreeStructureError::kOwnership);
      if (!id || *id != emitted_++) ordered_ = false;
      max_target_ = std::max(max_target_, to.value);
      const auto i = from.value;
      if (i >= index_.rows_.size()) return;
      auto& row = index_.rows_[i];
      if (row.patched) {
        auto& patch = index_.patch_offsets_[row.first];
        if (!previous) {
          patch.cursor = index_.patch_offsets_[row.first + 1].offset;
          row.demand = false;
        } else if (patch.cursor == UINT32_MAX) return;
        if (patch.cursor <= patch.offset ||
            index_.patches_[--patch.cursor] != Route{id, to, completion}) {
          patch.cursor = UINT32_MAX;
          return;
        }
        row.demand |= completion == FlowCompletion::kThrow;
        return;
      }
      if (i >= index_.base_size()) return;
      if (!previous) {
        row.first = index_.offsets_[i + 1];
        row.demand = false;
      }
      if (previous && row.first == UINT32_MAX) return;
      if (row.first > index_.offsets_[i + 1] || row.first <= index_.offsets_[i] ||
          index_.routes_[--row.first] != Route{id, to, completion}) {
        row.first = UINT32_MAX;
        return;
      }
      row.demand |= completion == FlowCompletion::kThrow;
    }
    void Seal(const RecoveryFlow& flow) {
      sealed_ = ordered_ && emitted_ == flow.edges.size() && &flow == &flow_ &&
                (!emitted_ || max_target_ < flow.events.size()) &&
                flow.linked_edges && !flow.retired_edges &&
                !flow.edge_activity_revision;
      stamp_ = flow.TopologyStamp();
    }
    bool Matches(const FlowTraversal& index, const RecoveryFlow& flow) const {
      return !finished_ && sealed_ && &index == &index_ && revision_ == index.ProofRevision() &&
             &flow == &flow_ &&
             flow.linked_edges && stamp_ == flow.TopologyStamp();
    }
   private:
    FlowTraversal& index_;
    const RecoveryFlow& flow_;
    FlowTopologyStamp stamp_{};
    friend class FlowTraversal;
    std::uint64_t revision_;
    std::size_t emitted_ = 0;
    std::uint32_t max_target_ = 0;
    bool ordered_ = true, sealed_ = false, finished_ = false;
  };

  // Proof users and handler entries share the same sparse layout, with
  // independent owners. Allocate payloads only for touched ID ranges.
  static constexpr std::size_t kSparsePage = 64;
  template<class Page>
  class SparsePages {
   public:
    explicit SparsePages(std::pmr::memory_resource* memory) : pages_(memory), directory_(memory) {}
    void Clear() {
      directory_.clear();
      pages_.clear();
    }
   protected:
    const Page* Find(std::uint32_t source) const {
      const auto page = source / kSparsePage;
      if (page >= directory_.size() || !directory_[page]) return nullptr;
      return &pages_[*directory_[page]];
    }
    Page& Ensure(std::uint32_t source, std::size_t count) {
      if (source >= count) throw TreeStructureError::kOwnership;
      if (source / kSparsePage >= directory_.size()) directory_.resize(1 + (count - 1) / kSparsePage);
      auto& page = directory_[source / kSparsePage];
      if (!page) {
        const FlowLink slot{pages_.size()};
        pages_.emplace_back();
        page = slot;
      }
      return pages_[*page];
    }
    std::pmr::vector<Page> pages_;
   private:
    std::pmr::vector<FlowLink> directory_;
  };

  class SparseHeads : public SparsePages<std::array<FlowLink, kSparsePage>> {
   public:
    explicit SparseHeads(std::pmr::memory_resource* memory) : SparsePages(memory) {}
    FlowLink First(std::uint32_t source) const {
      const auto* page = Find(source);
      return page ? (*page)[source % kSparsePage] : FlowLink{};
    }
    FlowLink& Head(std::uint32_t source, std::size_t count) {
      return Ensure(source, count)[source % kSparsePage];
    }
  };

  // The hot row is rebuilt even on exact replay. Only a fresh transition
  // to the escape value makes a retained wide counter visible again.
 private:
  static constexpr unsigned kWide = 31;
  class WideCounts : public SparsePages<std::array<std::size_t, kSparsePage>> {
   public:
    WideCounts() : SparsePages(std::pmr::new_delete_resource()) {}
    std::size_t& At(std::uint32_t point, std::size_t size) {
      return Ensure(point, size)[point % kSparsePage];
    }
  } wide_counts_;
 public:
  void AwaitInput(std::size_t point) {
    auto& event = rows_[point];
    if (event.missing < kWide - 1) {
      ++event.missing;
      return;
    }
    auto& count = wide_counts_.At(static_cast<std::uint32_t>(point), rows_.size());
    if (event.missing == kWide) {
      ++count;
    } else {
      count = kWide;
      event.missing = kWide;
    }
  }
  void ResolveInput(std::size_t point) {
    auto& event = rows_[point];
    RequireTree(event.missing != 0, TreeStructureError::kOwnership);
    if (event.missing == kWide) {
      auto& count = wide_counts_.At(static_cast<std::uint32_t>(point), rows_.size());
      if (--count >= kWide) return;
    }
    --event.missing;
  }

  // Two masks encode four states (single bit, overflow bit):
  // 00 absent, 10 inline, 01 packed pair, 11 reverse chain.
  // A pair uses both fields of one arc for targets, with no reserved ID bits.
  // Guarded commits are independent and never enter this table.
  struct ProofPage {
    std::array<FlowLink, kSparsePage> slots;
    std::uint64_t single_or_chain = 0, overflow = 0;
    std::uint32_t revision = 0;
  };
  class ProofRoutes : public SparsePages<ProofPage> {
   public:
    ProofRoutes() : SparsePages(std::pmr::new_delete_resource()) {}
    void Clear() {
      SparsePages::Clear();
      arcs_.clear();
      count_ = used_ = 0;
      revision_ = 0;
      any_ = false;
    }
    void Begin(std::size_t count) {
      count_ = count;
      used_ = 0;
      any_ = false;
      // A small proposal after a large one should touch only its own
      // pages. Never let an abandoned page become current on wraparound.
      if (++revision_ == 0) {
        SparsePages::Clear();
        ++revision_;
      }
    }
    void Subscribe(std::uint32_t source, std::uint32_t target) {
      if (target >= count_) throw TreeStructureError::kOwnership;
      auto& page = Ensure(source, count_);
      if (page.revision != revision_) {
        page.revision = revision_;
        page.single_or_chain = page.overflow = 0;
      }
      const auto bit = Bit(source);
      auto& slot = page.slots[source % kSparsePage];
      if (!(page.overflow & bit)) {
        if (!(page.single_or_chain & bit)) {
          const FlowLink direct{target};
          if (slot != direct) slot = direct;
          page.single_or_chain |= bit;
          any_ = true;
        } else if (*slot != target) {
          slot = Bind(target, slot);
          page.single_or_chain &= ~bit;
          page.overflow |= bit;
        }
        return;
      }
      if (arcs_[*slot].target == target) return;
      if (!(page.single_or_chain & bit)) {
        // Materialize the oldest target only on the third distinct run.
        // Bind may grow arcs_, so retain the slot index, never an arc reference.
        const auto oldest = Bind(*arcs_[*slot].next, {});
        arcs_[*slot].next = oldest;
        page.single_or_chain |= bit;
      }
      slot = Bind(target, slot);
    }
    // An empty or shorter candidate only retires subscriptions. The
    // revision gates every head, and Bind installs each reachable arc in
    // the current prefix. Preserve the old suffix for the next proposal.
    bool Finish() const { return any_; }
    bool Has(std::uint32_t source) const {
      const auto* page = Find(source);
      return page && page->revision == revision_ && ((page->single_or_chain | page->overflow) & Bit(source));
    }
    template<class Visit>
    void Withdraw(std::uint32_t source, const Visit& visit) const {
      const auto* page = Find(source);
      const auto bit = Bit(source);
      if (!page || page->revision != revision_) return;
      if (!(page->overflow & bit)) {
        if (page->single_or_chain & bit) visit(*page->slots[source % kSparsePage]);
        return;
      }
      auto link = page->slots[source % kSparsePage];
      if (!(page->single_or_chain & bit)) {
        const auto pair = arcs_[*link];
        visit(pair.target);
        visit(*pair.next);
        return;
      }
      for (; link; link = arcs_[*link].next) visit(arcs_[*link].target);
    }
   private:
    static std::uint64_t Bit(std::uint32_t source) {
      return std::uint64_t{1} << (source % kSparsePage);
    }
    struct Arc { std::uint32_t target; FlowLink next; };
    FlowLink Bind(std::uint32_t target, FlowLink next) {
      const FlowLink id{used_};
      if (used_ == arcs_.size()) arcs_.push_back({target, next});
      else {
        auto& arc = arcs_[used_];
        if (arc.target != target || arc.next != next) arc = {target, next};
      }
      ++used_;
      return id;
    }
    std::vector<Arc> arcs_;
    std::size_t count_ = 0, used_ = 0;
    std::uint32_t revision_ = 0;
    bool any_ = false;
  } proof_routes;

  // Only ordinal relationships survive. The candidate supplies every
  // payload, proof and execution bit. Bind in ascending ordinal order.
  // Rebinding a key leaves unrelated chains intact, even on abandonment.
  struct GuardUser { FlowLink key, next; };
  struct ObservationUser { FlowLink key, next, reference; };
  // Observation keys are compact state ordinals. Guard keys instead
  // name physical edges and may occupy just a few widely separated pages.
  class ObservationHeads {
   public:
    void Clear() { heads_.clear(); }
    FlowLink First(std::size_t key) const {
      return key < heads_.size() ? heads_[key] : FlowLink{};
    }
    FlowLink& Head(std::uint32_t key) {
      if (key >= heads_.size()) heads_.resize(std::size_t{key} + 1);
      return heads_[key];
    }
   private:
    std::vector<FlowLink> heads_;
  };
  class GuardHeads : private SparseHeads {
   public:
    GuardHeads() : SparseHeads(std::pmr::new_delete_resource()) {}
    void Clear() {
      SparseHeads::Clear();
      direct_key_.reset();
      direct_head_.reset();
    }
    FlowLink First(std::uint32_t key) const {
      return direct_key_ && key == *direct_key_ ? direct_head_ : SparseHeads::First(key);
    }
    FlowLink& Head(std::uint32_t key) {
      // A single physical edge can guard many clauses. Keep its head
      // inline for the method, even when an edit temporarily empties it.
      if (!direct_key_) direct_key_ = FlowLink{key};
      if (key == *direct_key_) return direct_head_;
      return SparseHeads::Head(key, std::size_t{key} + 1);
    }
   private:
    FlowLink direct_key_, direct_head_;
  };
  template<class Row, class Heads>
  class InitializationUsers {
   public:
    void Clear() {
      heads_.Clear();
      rows_.clear();
      detached_end_ = 0;
      active_ = false;
    }
    void Begin(std::size_t count) {
      // An empty program has no subscribers. Preserve the structural
      // chains for a later proposal, but hide them from edge activation.
      active_ = count != 0;
      if (!active_) return;
      Trim(count);
      if (!rows_.capacity()) rows_.reserve(count);
    }
    Row& Bind(std::size_t index, FlowLink key) {
      const bool replacing = index < rows_.size();
      if (replacing && rows_[index].key == key) {
        auto& row = rows_[index];
        if (index >= detached_end_) return row;
        if (key) {
          // For each key all retained but detached rows are above its
          // current head. Earlier ordinals have already been reconciled.
          auto& head = heads_.Head(*key);
          if (!head || *head < index) {
            if (row.next != head) row.next = head;
            head = FlowLink{index};
          }
        }
        if (index + 1 == detached_end_) detached_end_ = 0;
        return row;
      }
      if (!key && !replacing) return rows_.emplace_back();
      const FlowLink id{index};
      // Allocate the destination before detaching anything. Old heads
      // already exist, so subsequent lookups cannot relocate this one.
      auto* destination = key ? &heads_.Head(*key) : nullptr;
      auto& row = replacing ? rows_[index] : rows_.emplace_back();
      if (replacing) {
        if (row.key) DetachFrom(heads_.Head(*row.key), *id);
        if (destination) DetachFrom(*destination, *id);
      }
      row.key = key;
      row.next = destination ? *destination : FlowLink{};
      if (destination) *destination = id;
      if (index + 1 == detached_end_) detached_end_ = 0;
      return row;
    }
    FlowLink First(std::uint32_t key) const {
      return active_ ? heads_.First(key) : FlowLink{};
    }
    FlowLink Next(std::size_t index) const { return rows_[index].next; }
   protected:
    void Trim(std::size_t count) {
      while (rows_.size() > count) {
        const auto& row = rows_.back();
        if (row.key) {
          auto& head = heads_.Head(*row.key);
          // An abandoned edit may leave a disconnected suffix. Its old
          // links must never replace the live head during truncation.
          if (head && *head == rows_.size() - 1) head = row.next;
        }
        rows_.pop_back();
      }
      detached_end_ = std::min(detached_end_, count);
    }
    std::vector<Row> rows_;
    bool active_ = false;
   private:
    // Chains descend by ordinal. Move just the head, leaving the detached
    // suffix intact for Bind to compare. Each row is crossed at most once
    // per pass. No retained next link is followed until its row is live.
    void DetachFrom(FlowLink& head, std::uint32_t first) {
      if (!head || *head < first) return;
      if (*head > first) detached_end_ = std::max(detached_end_, std::size_t{*head} + 1);
      auto prior = head;
      do {
        prior = rows_[*prior].next;
      } while (prior && *prior >= first);
      head = prior;
    }
    std::size_t detached_end_ = 0;
    Heads heads_;
  };
  using InitializationGuards = InitializationUsers<GuardUser, GuardHeads>;
  InitializationGuards guards;

  // Index only dynamic observations. A literal inserted before a read
  // changes its reference ordinal but need not rebuild the state chain.
  class InitializationObservers : private InitializationUsers<ObservationUser, ObservationHeads> {
   public:
    using Base = InitializationUsers<ObservationUser, ObservationHeads>;
    using Base::Clear;
    using Base::First;
    using Base::Next;
    void Observe(std::size_t index, std::uint32_t state, std::size_t reference) {
      const FlowLink id{reference};
      if (!index) active_ = true;
      auto& row = Bind(index, FlowLink{state});
      if (row.reference != id) row.reference = id;
    }
    void Finish(std::size_t count) {
      active_ = count != 0;
      if (active_) Trim(count);
    }
    std::uint32_t Reference(std::size_t index) const { return *rows_[index].reference; }
  } observers;

  // The worker takes the buffers back after the method. Drop all links
  // before handoff and retain only independently allocated capacity.
  void Clear() {
    RetirePublication();
    ClearSubscriptions();
    wide_counts_.Clear();
    ClearOverlay();
    offsets_.clear();
    routes_.clear();
  }
  std::uint64_t ProofRevision() const { return proof_revision_; }
  std::size_t Size() const { return published_ ? rows_.size() : 0; }
  bool CoversAllEdges() const { return complete_; }
  const Event& operator[](std::size_t i) const { return rows_[i]; }
  void Demand(std::size_t i) { rows_[i].demand = true; }
  void RegisterInput(FlowPoint from) {
    RequireTree(from.value < rows_.size(), TreeStructureError::kOwnership);
    rows_[from.value].inputs = true;
  }
  void RegisterInitializer(FlowPoint from) {
    RequireTree(from.value < rows_.size(), TreeStructureError::kOwnership);
    rows_[from.value].initializers = true;
  }
  void RegisterCallback(const FlowEdge& edge) {
    RequireTree(edge.from.value < rows_.size(), TreeStructureError::kOwnership);
    auto& event = rows_[edge.from.value];
    event.callbacks = true;
    if (edge.completion != FlowCompletion::kConservativeCleanup) event.demand = true;
  }
  // Candidate-local proof, never inherited from a matching topology.
  void SetReadCompletion(std::size_t i, FlowReadCompletion state) {
    rows_[i].initialized_read = state == FlowReadCompletion::kInitialized;
  }
  FlowReadCompletion ReadCompletion(std::size_t i) const {
    return rows_[i].initialized_read ? FlowReadCompletion::kInitialized : FlowReadCompletion::kUnproved;
  }
  // First readiness, assignment changes and proof revocation still wake.
  void IgnoreKindWidening(std::size_t i) { rows_[i].constant_kinds = true; }

  // A normal/throw fork can still have only one guarded proof. Keep
  // the physical route ordinal, never the completion kind or a prior ID.
  bool BindDirectCommit(std::size_t point, FlowLink guard) {
    auto& row = rows_[point];
    if (row.commit != CommitRoute::kNone) return false;
    const auto routes = Out(point);
    if (complete_ && !routes.empty() && routes.size() <= 2) {
      if (routes.front().id == guard) row.commit = CommitRoute::kFirst;
      else if (routes.size() == 2 && routes.back().id == guard) row.commit = CommitRoute::kSecond;
    }
    if (row.commit == CommitRoute::kNone) row.commit = CommitRoute::kLists;
    return row.commit != CommitRoute::kLists;
  }
  FlowLink DirectCommit(std::size_t point) const {
    const auto route = rows_[point].commit;
    if (route == CommitRoute::kFirst) return Out(point).front().id;
    if (route == CommitRoute::kSecond) return Out(point).back().id;
    return {};
  }
  void PromoteCommit(std::size_t point) { rows_[point].commit = CommitRoute::kLists; }
  void ActivateCommit(std::size_t point) { rows_[point].active_commit = true; }
  FlowLink ActiveCommit(std::size_t point) const {
    return rows_[point].active_commit ? DirectCommit(point) : FlowLink{};
  }

  // The builder reserves one contiguous entry per ExprId. Reuse that
  // inverse instead of allocating an event -> expression arc per raw OpId.
  // Check each occurrence: a detached or edited graph can have a different
  // layout. One mismatch disables the shortcut for the entire candidate.
  void BindResult(const FlowOriginalResult& site) {
    if (!result_base_) return;
    const auto point = site.entry.value;
    if (point >= rows_.size() || point < *result_base_ ||
        point - *result_base_ != site.expression.value) {
      result_base_.reset();
      return;
    }
    rows_[point].result_user = true;
  }
  bool IndexedResults() const { return result_base_.has_value(); }
  FlowOptionalId<ExprId> ResultUser(std::size_t point) const {
    if (!result_base_ || !rows_[point].result_user) return {};
    return ExprId{static_cast<std::uint32_t>(point - *result_base_)};
  }
  std::span<const Route> Out(std::size_t i) const {
    const auto& row = rows_[i];
    if (!row.patched)
      return std::span<const Route>(routes_).subspan(row.first, offsets_[i + 1] - row.first);
    const auto first = patch_offsets_[row.first].offset;
    return std::span<const Route>(patches_).subspan(first, patch_offsets_[row.first + 1].offset - first);
  }

  void Refresh(const RecoveryFlow& flow, Replay* replay = nullptr) {
    // A stale builder must not replace a newer publication via the cold
    // fallback. Missing link evidence within the current trial is allowed.
    if (replay && &replay->index_ == this)
      RequireTree(replay->revision_ == proof_revision_, TreeStructureError::kOwnership);
    const bool reuse = replay && replay->Matches(*this, flow) && !offsets_.empty();
    RetirePublication();
    try {
      RefreshRows(flow, reuse);
    } catch (...) {
      // An in-place patch edit can have overwritten earlier rows. Its
      // immutable base is intact. A failed cold build has no such base.
      if (!reuse) {
        offsets_.clear();
        routes_.clear();
      }
      ClearOverlay();
      ClearSubscriptions();
      result_base_.reset();
      complete_ = false;
      throw;
    }
    published_ = true;
    if (replay && &replay->index_ == this) replay->finished_ = true;
  }
 private:
  void RetirePublication() {
    ++proof_revision_;
    published_ = complete_ = false;
    result_base_.reset();
  }
  void ClearSubscriptions() {
    proof_routes.Clear();
    guards.Clear();
    observers.Clear();
  }
  void ClearOverlay() {
    rows_.clear();
    patches_.clear();
    patch_offsets_.clear();
  }
  void RefreshRows(const RecoveryFlow& flow, bool reuse) {
    using Error = TreeStructureError;
    RequireTree(flow.edges.size() <= UINT32_MAX, Error::kResourceLimit);
    const auto prior = rows_.size();
    if (!flow.expressions.empty()) result_base_ = flow.expressions.front().value;
    std::size_t written = 0, patch_count = 0;
    const auto append_offset = [&](std::uint32_t start) {
      if (patch_count == patch_offsets_.size()) patch_offsets_.push_back({start, 0});
      else if (patch_offsets_[patch_count].offset != start) patch_offsets_[patch_count].offset = start;
      ++patch_count;
    };
    if (!reuse) {
      offsets_.clear();
      routes_.clear();
      if (!offsets_.capacity()) offsets_.reserve(flow.events.size() + 1);
      if (!routes_.capacity()) routes_.reserve(flow.edges.size());
    }
    // Keep prior cursors until their row is consumed. Append new rows
    // directly rather than zero-initializing and overwriting each event.
    // Avoid reallocating on every one-row extension of a worker buffer.
    // Start at the first known size, then let the vector grow geometrically.
    if (!rows_.capacity()) rows_.reserve(flow.events.size());
    if (prior > flow.events.size()) rows_.resize(flow.events.size());
    std::size_t next = 0;
    bool inactive_head = false;
    for (std::size_t i = 0; i < flow.events.size(); ++i) {
      const auto& event = flow.events[i];
      const bool prior_patch = reuse && i < prior && rows_[i].patched;
      const bool match = reuse && !prior_patch && i < prior && i < base_size() &&
          (event.outgoing ? rows_[i].first == offsets_[i] : offsets_[i] == offsets_[i + 1]);
      // Capture identity stays on the physical event. Resumption only
      // needs to know whether an additional input blocks the shortcut.
      Event hot{};
      hot.expression = event.expression;
      hot.kind = event.kind;
      hot.resume_blocked = event.input || event.definition.has_value() ||
                           event.carried_intrinsic || event.initialized_receiver_read;
      hot.nonthrowing_bind = event.NonThrowingIterationBinding();
      if (match) {
        hot.first = offsets_[i];
        hot.demand = event.outgoing && event.expression && rows_[i].demand;
        next += offsets_[i + 1] - hot.first;
        rows_[i] = hot;
        continue;
      }
      // The two output prefixes grow independently. A preceding insertion
      // can overwrite an unread descriptor or payload. In either case
      // rebuild from the current physical links, never a stale suffix.
      if (prior_patch && rows_[i].first >= patch_count) {
        const auto ordinal = rows_[i].first;
        const auto [first, cursor] = patch_offsets_[ordinal];
        const auto end = patch_offsets_[ordinal + 1].offset;
        if (first >= written && (event.outgoing ? first < end && cursor == first : first == end)) {
          if (first != written && first != end)
            std::move(patches_.begin() + first, patches_.begin() + end, patches_.begin() + written);
          hot.patched = true;
          hot.first = static_cast<std::uint32_t>(patch_count);
          hot.demand = event.outgoing && event.expression && rows_[i].demand;
          append_offset(static_cast<std::uint32_t>(written));
          written += end - first;
          next += end - first;
          rows_[i] = hot;
          continue;
        }
      }
      // A former patch may have returned to the immutable base. Certify
      // that before writing: a speculative write followed by a rewind
      // could destroy an unread patch while leaving its offset intact.
      // A row restored after shrink or a failed overlay has no prior
      // cursor either. Compare it directly before allocating a patch.
      if (reuse && (prior_patch || i >= prior) && i < base_size() && MatchesBase(flow, i, hot)) {
        hot.first = offsets_[i];
        next += offsets_[i + 1] - hot.first;
        if (i < prior) rows_[i] = hot;
        else rows_.push_back(hot);
        continue;
      }
      if (reuse) {
        hot.patched = true;
        hot.first = static_cast<std::uint32_t>(patch_count);
        append_offset(static_cast<std::uint32_t>(written));
      } else {
        hot.first = static_cast<std::uint32_t>(routes_.size());
        offsets_.push_back(hot.first);
      }
      for (auto link = event.outgoing; link;) {
        RequireTree(*link < flow.edges.size() && next < flow.edges.size(), Error::kOwnership);
        const auto& physical = flow.edges[*link];
        RequireTree(physical.from.value == i && physical.to.value < flow.events.size(), Error::kTarget);
        inactive_head |= !physical.active;
        const Route route{link, physical.to, physical.completion};
        if (!reuse) routes_.push_back(route);
        else if (written == patches_.size()) {
          patches_.push_back(route);
          ++written;
        } else patches_[written++] = route;
        ++next;
        if (physical.active && physical.completion == FlowCompletion::kThrow && event.expression)
          hot.demand = true;
        link = physical.outgoing;
      }
      if (i < prior) rows_[i] = hot;
      else rows_.push_back(hot);
    }
    if (!reuse) offsets_.push_back(static_cast<std::uint32_t>(routes_.size()));
    if (patch_count) append_offset(static_cast<std::uint32_t>(written));
    patch_offsets_.resize(patch_count);
    patches_.resize(written);
    // Independent callers may omit physical heads while providing throw sites.
    complete_ = !inactive_head && !flow.retired_edges && next == flow.edges.size();
    if (inactive_head || next != flow.ActiveEdgeCount()) {
      for (const auto& edge : flow.edges) {
        if (!edge.active || edge.completion != FlowCompletion::kThrow) continue;
        RequireTree(edge.from.value < rows_.size(), Error::kOwnership);
        if (rows_[edge.from.value].expression) Demand(edge.from.value);
      }
    }
  }
  bool MatchesBase(const RecoveryFlow& flow, std::size_t point, Event& hot) const {
    auto link = flow.events[point].outgoing;
    bool throwing = false;
    for (auto j = offsets_[point]; j < offsets_[point + 1]; ++j) {
      if (!link || *link >= flow.edges.size()) return false;
      const auto& edge = flow.edges[*link];
      if (edge.from.value != point || !edge.active || edge.to.value >= flow.events.size() ||
          routes_[j] != Route{link, edge.to, edge.completion}) return false;
      throwing |= edge.completion == FlowCompletion::kThrow;
      link = edge.outgoing;
    }
    if (link) return false;
    hot.demand = throwing && hot.expression;
    return true;
  }
  std::size_t base_size() const { return offsets_.empty() ? 0 : offsets_.size() - 1; }
  std::uint64_t proof_revision_ = 0;
  bool published_ = false, complete_ = false;
  std::optional<std::uint32_t> result_base_;
  std::vector<Event> rows_;
  std::vector<std::uint32_t> offsets_;
  std::vector<Patch> patch_offsets_;
  std::vector<Route> routes_, patches_;
};
}  // namespace abcd::source
#endif

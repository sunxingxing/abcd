// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>
#include <optional>

#include "abcd/graph/dominance.h"

namespace abcd::graph {
// Node-bounded single-entry/single-exit regions on one acyclic projection.
// Both parent indexes must use sites.size() for their virtual root. The
// owner supplies fresh site storage so richer frontends can embed the three
// fields in existing rows without duplicating the control graph.
struct RegionSite {
  std::uint32_t enclosing = 0;
  bool opens_region = false;
  bool blocked = false;
};

template <class Parents, class Sites>
class RegionTree {
 public:
  RegionTree(const Parents& dom, const Parents& post, Sites& sites)
      : dom_(dom), post_(post), sites_(sites) {}

  // Attach only after both immediate parents are final. Equal successors
  // give an empty decision. The real stop is excluded from its region.
  void Open(std::uint32_t header, bool distinct) {
    const auto stop = post_.Parent(header);
    sites_[header].opens_region =
        distinct && stop < sites_.size() && dom_.Parent(stop) == header;
  }
  // Visit in dominator-parent-first order after opening all candidates.
  void Attach(std::uint32_t id) {
    const auto parent = dom_.Parent(id);
    sites_[id].enclosing =
        parent == sites_.size()
            ? parent
            : (sites_[parent].opens_region && post_.Parent(parent) != id
                   ? parent
                   : sites_[parent].enclosing);
  }
  // Reverse topological order propagates semantic barriers to ancestors.
  void ObserveSite(std::uint32_t id, bool linear) {
    auto& site = sites_[id];
    site.blocked |= !linear;
    if (site.blocked && site.enclosing != sites_.size())
      sites_[site.enclosing].blocked = true;
  }
  // Every physical arc, including parallel edges and projected entries,
  // must be internal, enter at the header, or leave at the exclusive stop.
  void ObserveArc(std::uint32_t source, std::uint32_t target) {
    const auto from = sites_[source].enclosing;
    const auto to = sites_[target].enclosing;
    if (from == to || to == source) return;
    if (from == sites_.size() || post_.Parent(from) != target ||
        sites_[from].enclosing != to)
      closed_ = false;
  }
  bool Seal() {
    sealed_ = closed_;
    return sealed_;
  }
  std::optional<std::uint32_t> Join(std::uint32_t header) const {
    if (!sealed_ || !sites_[header].opens_region) return {};
    return post_.Parent(header);
  }
  std::optional<std::uint32_t> LinearJoin(std::uint32_t id) const {
    return sites_[id].blocked ? std::nullopt : Join(id);
  }

 protected:
  const Parents& dom_;
  const Parents& post_;
  Sites& sites_;

 private:
  bool closed_ = true;
  bool sealed_ = false;
};

// Direct adapter for finalized normal block projections. Both trees must
// come from this view, with entry zero and a single virtual reverse root.
// Empty means unavailable. Never index only a reachable subset as if it
// described all entries. A cyclic view requires separate loop proofs.
template <class Block>
std::vector<RegionSite> IndexForwardRegions(
    ir::ControlFlow<Block> flow, const DominatorTree& dominance,
    const DominatorTree& postdominance) {
  if (dominance.entry_reaches_cycle || flow.Size() >= UINT32_MAX ||
      dominance.nodes.size() != flow.Size() ||
      postdominance.nodes.size() != flow.Size() + 1)
    return {};
  struct Parents {
    const DominatorTree& tree;
    std::uint32_t root;
    std::uint32_t Parent(std::uint32_t id) const {
      return tree.nodes[id].parent.value_or(ir::BlockId{root}).value;
    }
  };
  const auto size = static_cast<std::uint32_t>(flow.Size());
  const Parents dom{dominance, size}, post{postdominance, size};
  std::vector<RegionSite> sites(size, RegionSite{UINT32_MAX});
  RegionTree tree(dom, post, sites);
  for (std::uint32_t id = 0; id < size; ++id) {
    if (sites[id].enclosing != UINT32_MAX) continue;
    // A compacted run can put a child before its immediate dominator.
    // Walk only the unattached prefix of the parent chain. Until Attach
    // publishes the owner, its slot links back to the waiting child.
    auto current = id, waiting = size;
    for (;;) {
      const auto parent = dom.Parent(current);
      const auto stamp = dominance.nodes[current].begin;
      if (!stamp || !postdominance.nodes[current].begin || !flow.Valid(current) ||
          (current == 0 ? parent != size
                        : parent >= size || dominance.nodes[parent].begin >= stamp))
        return {};
      if (flow.Count(current) == 2)
        tree.Open(current, flow.Target(current, 0) != flow.Target(current, 1));
      if (parent == size || sites[parent].enclosing != UINT32_MAX) break;
      sites[current].enclosing = waiting;
      waiting = current;
      current = parent;
    }
    tree.Attach(current);
    while (waiting != size) {
      const auto child = waiting;
      waiting = sites[child].enclosing;
      tree.Attach(child);
    }
  }
  for (std::uint32_t id = 0; id < size; ++id)
    for (std::size_t e = 0; e < flow.Count(id); ++e) {
      const auto target = flow.Target(id, e).value;
      if (target >= size) return {};
      tree.ObserveArc(id, target);
    }
  if (!tree.Seal()) return {};
  return sites;
}
}  // namespace abcd::graph

// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../phase_arena.h"
#include "flow_initialization_cuts.h"
#include "tree_checks.h"
#include "recovery_scratch.h"
#include <algorithm>
#include <limits>
#include <stdexcept>
namespace abcd::source {
std::variant<FlowInitializationCertificates,TreeStructureError> FindFlowInitializationCertificates(
    const RecoveryFlow& flow,const FlowDominance& order,
    std::span<const std::optional<FlowPoint>> anchors, InitializationCensus census,
    FlowInitializationBuffers* buffers) {
  try {
    PhaseArena memory;
    RequireTree(anchors.size()==flow.bindings.size(),TreeStructureError::kOwnership);
    // A dominating gen certifies completion if its dominance subtree contains
    // no kill of THIS unit. Resets outside that subtree must revisit the gen
    // before any dominated query. Heavy-path differences index exactly the
    // units entered from inactive/unknown contexts; nested entry preserves the
    // parent unit. At subtree exit only the latest reset of the queried
    // unit matters. Uncertified states use the same full must equations.
    struct Kill {
      std::size_t first, last;
      std::uint32_t point;

      bool Merge(const Kill& other) {
        if (point != other.point || last < other.first || other.last < first) return false;
        first = std::min(first, other.first);
        last = std::max(last, other.last);
        return true;
      }
    };
    struct Query {std::size_t unit;std::uint32_t begin,end;SymbolId binding;};
    const auto& nodes = order.Tree().nodes;
    std::pmr::vector<Kill> kills(&memory);std::pmr::vector<Query> certificates(&memory);
    FlowInitializationCertificates result;
    if (buffers) {
      result.clear.swap(buffers->clear_flags);
      if (census == InitializationCensus::kReachableIncoming) result.incoming.swap(buffers->incoming);
      result.clear.clear();
      result.incoming.clear();
    }
    result.clear.resize(flow.bindings.size());
    const auto& scopes = flow.scopes;
    const auto lexical_paths=scopes?scopes->Paths():std::span<const FlowScopePath>{};
    const auto lexical_regions=scopes?scopes->Regions():std::span<const FlowScopeRegion>{};
    const auto loop_paths = scopes && scopes->loops ? scopes->loops->Paths()
                                                    : std::span<const FlowScopePath>{};
    const auto physical=lexical_paths.size(),iterations=loop_paths.size();
    const auto loop_position = [&](StmtId id) -> std::optional<ScopePosition> {
      if (const auto* region = scopes->LoopRegion(id)) return region->first;
      return {};
    };
    RequireTree(physical<=std::numeric_limits<std::size_t>::max()-iterations-1,TreeStructureError::kResourceLimit);
    const auto units=physical+iterations;
    std::size_t first_unit = units, past_unit = 0;
    std::uint32_t first_begin = std::numeric_limits<std::uint32_t>::max(), past_point = 0;
    bool common_end = true;
    std::uint32_t last_reset = 0;
    const auto kill=[&](std::size_t first,std::size_t last,FlowPoint point) {
      RequireTree(first<last&&last<=units,TreeStructureError::kScope);
      const auto position = nodes[point.value].begin;
      // Reset at the declaration itself precedes its successful gen.
      if (position <= first_begin || position >= past_point || last <= first_unit || first >= past_unit)
        return;
      if (certificates.size() == 1) {
        result.clear[certificates.front().binding.value] = 0;
        return;
      }
      // With one queried unit and a common subtree end, every surviving
      // reset covers that unit and precedes that end. Only the greatest
      // position can matter, even when edge order differs from tree order.
      if (common_end && past_unit - first_unit == 1) {
        last_reset = std::max(last_reset, position);
        return;
      }
      const auto left = std::max(first, first_unit) - first_unit;
      const auto right = std::min(last, past_unit) - first_unit;
      // Parallel completions must participate in the incoming census,
      // but their reset ranges at the same event may overlap or touch.
      const Kill reset{left, right, position};
      if (kills.empty() || !kills.back().Merge(reset)) kills.push_back(reset);
    };
    const auto position=[](const auto& context,const auto& regions)->std::optional<ScopePosition> {
      return std::visit([&](const auto& value)->std::optional<ScopePosition>{using T=std::decay_t<decltype(value)>;
        if constexpr(std::is_same_v<T,ScopeId>||std::is_same_v<T,StmtId>) {
          if(value.value<regions.size()&&regions[value.value].first<regions[value.value].last)return regions[value.value].first;
        } else if constexpr(std::is_same_v<T,EnclosingScope>)
          if(value.scope.value<regions.size()&&regions[value.scope.value].first<regions[value.scope.value].last)return regions[value.scope.value].first;
        return {};},context);
    };
    const auto difference=[&](const auto& paths,std::optional<ScopePosition> before,
        std::optional<ScopePosition> after,std::size_t offset,FlowPoint point) {
      while(after) {
        RequireTree(after->value<paths.size(),TreeStructureError::kScope);
        const auto head=paths[after->value].head;
        if(before) {
          RequireTree(before->value<paths.size(),TreeStructureError::kScope);const auto prior=paths[before->value].head;
          if(prior==head) {if(before->value<after->value)kill(offset+before->value+1,offset+after->value+1,point);return;}
          if(paths[prior.value].depth>=paths[head.value].depth){before=paths[prior.value].parent;continue;}
        }
        kill(offset+head.value,offset+after->value+1,point);after=paths[head.value].parent;
      }
    };
    const auto physical_entry=[&](const FlowScopeContext& before,const FlowScopeContext& after,FlowPoint point) {
      if(!physical||before==after)return;
      if(std::holds_alternative<CompletionOnlyScope>(after)) {
        if(!std::holds_alternative<CompletionOnlyScope>(before))kill(0,physical,point);
      } else difference(lexical_paths,position(before,lexical_regions),position(after,lexical_regions),0,point);
    };
    const auto iteration_entry=[&](const FlowLoopContext& before,const FlowLoopContext& after,FlowPoint point) {
      const auto guaranteed=[&](const FlowLoopContext& context)->std::optional<ScopePosition> {
        if(const auto* exited=std::get_if<ExitedLoopScope>(&context)) {
          const auto at=loop_position(exited->loop);
          if(at&&at->value<iterations)return loop_paths[at->value].parent;return {};
        }
        if (const auto* id = std::get_if<StmtId>(&context)) return loop_position(*id);
        return {};
      };
      if(iterations&&before!=after)difference(loop_paths,guaranteed(before),guaranteed(after),physical,point);
    };
    for(std::size_t i=0;i<flow.bindings.size();++i) {
      const auto gen=anchors[i];if(!gen||!nodes[gen->value].begin)continue;
      const auto& binding=flow.bindings[i];if(flow.BindingUnit(SymbolId{static_cast<std::uint32_t>(i)})==FlowUnitCapability::kUnmodeled)continue;
      if(binding.allocation&&binding.allocation!=gen&&order.Dominates(*gen,*binding.allocation))continue;
      std::optional<std::size_t> unit;
      if(const auto* lifetime=std::get_if<ScopeBindingLifetime>(&binding.lifetime)) {
        if(!physical)continue;const auto at=position(FlowScopeContext{lifetime->scope},lexical_regions);if(!at||at->value>=physical)continue;unit=at->value;
      } else if(const auto* lifetime=std::get_if<LoopBindingLifetime>(&binding.lifetime)) {
        if(!iterations)continue;const auto at=loop_position(lifetime->loop);if(!at||at->value>=iterations)continue;unit=physical+at->value;
      }
      result.clear[i]=1;
      if(unit) {
        const auto node=nodes[gen->value];const SymbolId id{static_cast<std::uint32_t>(i)};
        if (!certificates.empty() && node.end != past_point) common_end = false;
        certificates.push_back({*unit, node.begin, node.end, id});
        first_unit = std::min(first_unit, *unit);
        past_unit = std::max(past_unit, *unit + 1);
        first_begin = std::min(first_begin, node.begin);
        past_point = std::max(past_point, node.end);
      }
    }
    // Only a certificate for a current lexical unit needs the graph-wide
    // reset index. Enclosing invocation units have no scope reset here.
    if (certificates.empty()) {
      return result;
    }
    if(scopes) {
      for(std::size_t i=0;i<flow.events.size();++i) {
        const auto& event=flow.events[i];const FlowPoint point{static_cast<std::uint32_t>(i)};
        if(event.scope&&(event.kind==FlowEventKind::kEnterScope||
            (event.kind==FlowEventKind::kLeaveScope&&scopes->Presence(*event.scope,point,FlowScopePhase::kAfter)!=FlowUnitPresence::kInactive)))
          if(const auto at=position(FlowScopeContext{*event.scope},lexical_regions);at&&at->value<physical)kill(at->value,at->value+1,point);
        if(event.loop_environment&&(event.kind==FlowEventKind::kEnterLoopEnvironment||event.kind==FlowEventKind::kEnterIterationEnvironment))
          if(const auto at=loop_position(*event.loop_environment);at&&at->value<iterations)kill(physical+at->value,physical+at->value+1,point);
        if(i<scopes->events.size())physical_entry(scopes->events[i].before,scopes->events[i].after,point);
        if(i<scopes->loop_events.size())iteration_entry(scopes->loop_events[i].before,scopes->loop_events[i].after,point);
      }
      // The cut proof needs every active edge, including unreachable
      // predecessors. Only the value-state census filters by reachability.
      const bool collect = census == InitializationCensus::kReachableIncoming;
      if (collect) {
        RequireTree(order.Matches(flow),
                    TreeStructureError::kOwnership);
        result.incoming.resize(flow.events.size());
      }
      for (std::size_t i = 0; i < flow.edges.size(); ++i) {
        const auto& edge = flow.edges[i];
        if(!edge.active)continue;
        if (collect && nodes[edge.from.value].begin && nodes[edge.to.value].begin)
          result.incoming[edge.to.value].Add(static_cast<std::uint32_t>(i));
        if(edge.to.value<scopes->events.size())physical_entry(edge.from.value<scopes->events.size()?scopes->events[edge.from.value].after:FlowScopeContext{UnmodeledScope{}},scopes->events[edge.to.value].before,edge.to);
        if(edge.to.value<scopes->loop_events.size())iteration_entry(edge.from.value<scopes->loop_events.size()?scopes->loop_events[edge.from.value].after:FlowLoopContext{UnmodeledScope{}},scopes->loop_events[edge.to.value].before,edge.to);
      }
    }
    if (last_reset) {
      for (const auto& query : certificates)
        if (last_reset > query.begin) result.clear[query.binding.value] = 0;
      return result;
    }
    if (kills.empty()) return result;
    auto width = past_unit - first_unit;
    // Use dense positions when their span is already bounded by the
    // sweep inputs. Otherwise project half-open ranges onto just the
    // declarations, reusing the query column as the coordinate table.
    // A single reset needs no tree or sorting in either representation.
    if (kills.size() > 1 && width > certificates.size() && width - certificates.size() > kills.size()) {
      const auto by_unit = [](const Query& a, const Query& b) { return a.unit < b.unit; };
      if (!std::is_sorted(certificates.begin(), certificates.end(), by_unit))
        std::sort(certificates.begin(), certificates.end(), by_unit);
      const auto rank = [&](std::size_t offset) {
        const auto it = std::lower_bound(certificates.begin(), certificates.end(), first_unit + offset,
            [](const Query& query, std::size_t unit) { return query.unit < unit; });
        return static_cast<std::size_t>(it - certificates.begin());
      };
      std::size_t kept = 0;
      for (auto reset : kills) {
        reset.first = rank(reset.first);
        reset.last = rank(reset.last);
        // Projection may remove a gap between ranges at the same event.
        if (reset.first == reset.last || (kept && kills[kept - 1].Merge(reset))) continue;
        kills[kept++] = reset;
      }
      if (!kept) return result;
      kills.resize(kept);
      // Both endpoints use lower_bound, so equal units are included or
      // excluded together. Each declaration keeps its own dominance span.
      width = certificates.size();
      first_unit = 0;
      for (std::size_t i = 0; i < width; ++i) certificates[i].unit = i;
    }
    if (kills.size() == 1) {
      const auto& reset = kills.front();
      for (const auto& query : certificates) {
        const auto unit = query.unit - first_unit;
        if (reset.first <= unit && unit < reset.last && query.begin < reset.point && reset.point < query.end)
          result.clear[query.binding.value] = 0;
      }
      return result;
    }
    // Equal subtree ends admit the entire filtered reset set before
    // the first query. Reduce by maximum in discovery order in that case.
    if (!common_end) {
      std::sort(kills.begin(), kills.end(), [](const Kill& a, const Kill& b) { return a.point < b.point; });
      std::sort(certificates.begin(), certificates.end(),
                [](const Query& a, const Query& b) { return a.end < b.end; });
    }
    // A leaf's ancestor path contains exactly one cover node per
    // covering update. Keep the latest admitted position at each node.
    std::pmr::vector<std::uint32_t> latest(&memory);
    RequireTree(width <= latest.max_size() / 2, TreeStructureError::kResourceLimit);
    latest.resize(2 * width);
    std::size_t used = 0;
    for (const auto& query : certificates) {
      while (used < kills.size() && kills[used].point < query.end) {
        const auto& reset = kills[used++];
        auto left = width + reset.first, right = width + reset.last;
        while (left < right) {
          if (left & 1) {
            latest[left] = std::max(latest[left], reset.point);
            ++left;
          }
          if (right & 1) {
            --right;
            latest[right] = std::max(latest[right], reset.point);
          }
          left >>= 1;
          right >>= 1;
        }
      }
      for (auto at = width + (query.unit - first_unit); at; at >>= 1) {
        if (latest[at] > query.begin) {
          result.clear[query.binding.value] = 0;
          break;
        }
      }
    }
    return result;
  }catch(TreeStructureError error){return error;}
  catch(const std::bad_alloc&){return TreeStructureError::kResourceLimit;}
  catch(const std::length_error&){return TreeStructureError::kResourceLimit;}
}
}

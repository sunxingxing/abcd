// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_FLOW_SCOPES_H_
#define ABCD_SOURCE_FLOW_SCOPES_H_
#include "tree_checks.h"
#include <algorithm>
#include <memory>
#include <span>
#include <utility>
#include <variant>
#include <vector>
namespace abcd::source {
struct FlowPoint;
struct CompletionOnlyScope {auto operator<=>(const CompletionOnlyScope&)const=default;};
struct IncomingScope {auto operator<=>(const IncomingScope&)const=default;};
struct UnmodeledScope {auto operator<=>(const UnmodeledScope&)const=default;};
// Cleanup may lose knowledge of nested cells while the invocation's body
// environment remains live. Keep that guaranteed ancestry separate from the
// unknown completion/descendant state.
struct EnclosingScope {ScopeId scope;auto operator<=>(const EnclosingScope&)const=default;};
using FlowScopeContext=std::variant<CompletionOnlyScope,IncomingScope,UnmodeledScope,ScopeId,EnclosingScope>;
struct FlowScopeEvent {
  FlowScopeContext before=CompletionOnlyScope{},after=CompletionOnlyScope{};
};
// Native lexical environments are source-created allocation sites, not
// canonical AST ScopeIds. The common forest owns their nesting and point
// contexts; a site never identifies the same dynamic cell across entries.
struct ExitedLoopScope {StmtId loop;auto operator<=>(const ExitedLoopScope&)const=default;};
// A known ancestor is a guarantee, not proof that unrelated pending source
// environments have already ended. Only explicit entry/exit facts prove that.
using FlowLoopContext=std::variant<IncomingScope,UnmodeledScope,StmtId,ExitedLoopScope>;
struct FlowLoopScopeEvent {FlowLoopContext before=UnmodeledScope{},after=UnmodeledScope{};};
struct ScopePosition {std::size_t value=0;auto operator<=>(const ScopePosition&)const=default;};
struct FlowScopeRegion {ScopePosition first,last;};
// Heavy paths partition the same forest. Positions are explicit index
// mappings, not ScopeId/StmtId casts; ancestor path differences take O(log S).
struct FlowScopePath {std::optional<ScopePosition> parent;ScopePosition head;std::uint32_t depth=0;};
struct LexicalFlowIndex {
  std::vector<FlowScopeRegion> regions;
  std::vector<FlowScopePath> paths;
};
// Native loops form a sparse forest in statement ID space. The emission
// sequence is the exact reuse key. Only actual members need Euler rows.
struct FlowLoopMember {
  StmtId loop;
  std::optional<StmtId> parent;
  bool operator==(const FlowLoopMember&) const = default;
};
struct LoopFlowIndex {
  struct Forest {
    std::vector<FlowLoopMember> members;
    std::vector<StmtId> ids;
    std::vector<FlowScopeRegion> regions;
    std::vector<FlowScopePath> paths;
  };
  std::variant<StmtId, Forest> data;
  [[nodiscard]] bool Matches(std::span<const FlowLoopMember> input) const {
    if (const auto* single = std::get_if<StmtId>(&data))
      return input.size() == 1 && input.front().loop == *single && !input.front().parent;
    return std::ranges::equal(std::get<Forest>(data).members, input);
  }
  [[nodiscard]] std::span<const FlowScopePath> Paths() const {
    static constexpr FlowScopePath root{};
    if (std::holds_alternative<StmtId>(data)) return {&root, 1};
    return std::get<Forest>(data).paths;
  }
  [[nodiscard]] const FlowScopeRegion* Region(StmtId id) const {
    static constexpr FlowScopeRegion root{{0}, {1}};
    if (const auto* single = std::get_if<StmtId>(&data)) return id == *single ? &root : nullptr;
    const auto& forest = std::get<Forest>(data);
    const auto& ids = forest.ids;
    const auto it = std::lower_bound(ids.begin(), ids.end(), id);
    return it != ids.end() && *it == id ? &forest.regions[it - ids.begin()] : nullptr;
  }
};
using SharedLoopIndex = std::shared_ptr<const LoopFlowIndex>;
[[nodiscard]] SharedLoopIndex BuildLoopFlowIndex(std::span<const FlowLoopMember>,
                                               SharedLoopIndex* cache = nullptr);
enum class FlowScopePhase : std::uint8_t {kBefore,kAfter};
enum class FlowUnitPresence : std::uint8_t {kActive,kInactive,kUnmodeled,kCompletionOnly};
enum class FlowUnitTransfer : std::uint8_t {kPreserved,kEnded,kUnmodeled};
// Static ability to track the current unit, independent of a scalar domain,
// initialization and access. Current identity still uses per-edge transfer.
enum class FlowUnitCapability : std::uint8_t {kCurrent,kCompletionOnly,kUnmodeled};
// Immutable per-projection lexical activation contexts. Euler intervals index
// containment, never runtime cell equality. Unknown cleanup must retain value
// demand while invalidating substitutions, rather than pretend a definite exit.
struct FlowScopes {
  FlowScopes() = default;
  explicit FlowScopes(std::shared_ptr<const LexicalFlowIndex> index) : lexical(std::move(index)) {}
  std::shared_ptr<const LexicalFlowIndex> lexical;
  std::vector<FlowScopeEvent> events;
  SharedLoopIndex loops;
  [[nodiscard]] const FlowScopeRegion* LoopRegion(StmtId id) const {
    return loops ? loops->Region(id) : nullptr;
  }
  std::vector<FlowLoopScopeEvent> loop_events;
  [[nodiscard]] std::span<const FlowScopeRegion> Regions() const {
    return lexical ? std::span<const FlowScopeRegion>{lexical->regions} : std::span<const FlowScopeRegion>{};
  }
  [[nodiscard]] std::span<const FlowScopePath> Paths() const {
    return lexical ? std::span<const FlowScopePath>{lexical->paths} : std::span<const FlowScopePath>{};
  }
  [[nodiscard]] FlowUnitPresence Presence(ScopeId,FlowPoint,FlowScopePhase) const;
  [[nodiscard]] FlowUnitTransfer Transfer(ScopeId,FlowPoint,FlowPoint) const;
  [[nodiscard]] FlowUnitPresence LoopPresence(StmtId,FlowPoint,FlowScopePhase) const;
  [[nodiscard]] FlowUnitTransfer LoopTransfer(StmtId,FlowPoint,FlowPoint) const;
};
[[nodiscard]] std::shared_ptr<const LexicalFlowIndex> BuildLexicalFlowIndex(const FunctionTree&);
}
#endif

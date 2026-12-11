// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_FLOW_SCOPES_H_
#define ABCD_SOURCE_FLOW_SCOPES_H_
#include "tree_checks.h"
#include <memory>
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
struct FlowLoopScope {std::optional<StmtId> parent;};
struct ScopePosition {std::size_t value=0;auto operator<=>(const ScopePosition&)const=default;};
struct FlowScopeRegion {ScopePosition first,last;};
// Heavy paths partition the same forest. Positions are explicit index
// mappings, not ScopeId/StmtId casts; ancestor path differences take O(log S).
struct FlowScopePath {std::optional<ScopePosition> parent;ScopePosition head;std::uint32_t depth=0;};
struct LexicalFlowIndex {
  std::vector<FlowScopeRegion> regions;
  std::vector<FlowScopePath> paths;
};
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
  std::shared_ptr<const LexicalFlowIndex> lexical;
  std::vector<FlowScopeEvent> events;
  std::vector<FlowScopeRegion> loop_regions;
  std::vector<FlowScopePath> loop_paths;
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
[[nodiscard]] std::shared_ptr<const LexicalFlowIndex> BuildLexicalFlowIndex(const FunctionTree&,TreeCheckBudget&);
[[nodiscard]] std::shared_ptr<FlowScopes> MakeFlowScopes(std::shared_ptr<const LexicalFlowIndex>,TreeCheckBudget&);
[[nodiscard]] std::shared_ptr<FlowScopes> MakeFlowScopes(const FunctionTree&,TreeCheckBudget&);
void IndexFlowLoopScopes(FlowScopes&,std::span<const std::optional<FlowLoopScope>>,TreeCheckBudget&);
}
#endif

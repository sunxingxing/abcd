#ifndef ABCD_SOURCE_TREE_EDGE_FLOW_H_
#define ABCD_SOURCE_TREE_EDGE_FLOW_H_

#include "recovery_scratch.h"
#include "tree_flow.h"
#include <functional>

namespace abcd::source {
class CompletionTreeView;
struct ForInEmissionView;
struct ForOfEmissionView;
struct ForOfExitCopies;
// Internal to fresh TreeFlow verification. Consume is called only at the
// control check's exact edge boundary, never at a guessed target-block entry.
class TreeEdgeFlow {
 public:
  TreeEdgeFlow(const analysis::ValueProgram& graph, const EvaluationPlan& evaluation,
      const FunctionTree& tree, TreeFlow& flow, std::span<std::uint8_t> declared,
      std::span<std::uint8_t> assigned, TreeCheckBudget& budget,
      const CompletionTreeView& sequences, const ForOfEmissionView* iteration = nullptr,
      const ForInEmissionView* enumeration = nullptr);
  void Consume(analysis::IncomingKey incoming, const BlockStmt& block, std::uint32_t& child,
      bool on_exhaustion = false);
  void Decision(analysis::EdgeId incoming, ExprId expression, bool result);
  void Select(analysis::EdgeId incoming, analysis::ValueId phi, std::optional<SymbolId> target, ExprId value);
  void SelectCopies(analysis::EdgeId incoming, analysis::ValueId phi, ExprId expression);
  void Stage(analysis::OpId operation, const BlockStmt& block, std::uint32_t& child,
      ExprId* sequence = nullptr);
  void StageClose(ControlId, const BlockStmt&, std::uint32_t&, ExprId* = nullptr,
      std::optional<analysis::OpId> entry = {});
  void EmbeddedStages(const std::function<void(analysis::OpId, ExprId)>& root);
  void IndexResults();
  void BindResults();
  void Catch(analysis::WorkBlockId handler, const BlockStmt& block, std::uint32_t& child);
  [[nodiscard]] bool HasCopies(analysis::EdgeId edge) const;
  void Forwarded(const ForInEmissionView&);
  void ProtocolOwned(const ForOfEmissionView&);
  void Finish();
  void Bind(std::optional<SymbolId>& binding, SymbolId symbol, TemporaryReason reason);
 private:
  bool ResultCopy(std::size_t copy) const;
  bool ResultSlot(CatchSlotId slot) const;
  std::size_t PrefixCount(std::size_t bundle) const;
  std::size_t SharedCount(const StageGroup&) const;
  const LoopStepStages* StepPlan(const analysis::EdgeId*) const;
  void ConsumeImpl(analysis::IncomingKey incoming, const BlockStmt& block, std::uint32_t& child, std::optional<ExprId>* sequence);
  void CheckAssignment(analysis::IncomingKey incoming, ExprId expression, bool allow_phi_expression);
  ExprId Assignment(analysis::IncomingKey incoming, const BlockStmt& block, std::uint32_t& child,
      bool allow_phi_expression = false);
  const analysis::ValueProgram& graph_;
  const EvaluationPlan& evaluation_;
  const FunctionTree& tree_;
  const CompletionTreeView& sequences_;
  TreeFlow& flow_;
  std::span<std::uint8_t> declared_;
  std::span<std::uint8_t> assigned_;
  TreeCheckBudget& budget_;
  const ForOfEmissionView* iteration_;
  const ForInEmissionView* enumeration_;
  // Placement indexes die with this verifier. The published flow keeps only
  // the checked correspondence, so return these bytes from its live charge.
  RecoveryScratch scratch_{budget_};
  template<class T> void ScratchArray(std::pmr::vector<T>& values, std::size_t count) {
    budget_.Step(count);
    values.resize(count);
  }
  std::pmr::vector<std::optional<std::size_t>> bundles_{&scratch_};
  std::pmr::vector<std::uint8_t> visited_{&scratch_};
  std::optional<std::size_t> entry_;
  std::pmr::vector<std::optional<std::size_t>> throws_{&scratch_}, catches_{&scratch_};
  std::pmr::vector<std::uint8_t> committed_{&scratch_}, shared_staged_{&scratch_}, embedded_staged_{&scratch_};
  std::pmr::vector<std::uint8_t> close_staged_{&scratch_}, embedded_closes_{&scratch_}, embedded_forwarding_{&scratch_};
};
}  // namespace abcd::source
#endif

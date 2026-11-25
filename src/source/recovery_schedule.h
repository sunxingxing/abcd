#ifndef ABCD_SOURCE_RECOVERY_SCHEDULE_H_
#define ABCD_SOURCE_RECOVERY_SCHEDULE_H_
#include "tree_checks.h"
#include "recovery_changes.h"
#include <initializer_list>
#include <array>
#include <limits>

namespace abcd::source {
enum class RecoveryPass {
  kDeclarations,kConstants,kBindingValues,kAliases,kStoredResults,kDeadDefinitions,kInitialValues,
  kBindings,kSnapshots,kStorage,kStatementValues,kInertStatements,kInertOperands,kLoopInitializers,kLoopDeclarations,kDeclarationKinds
};
enum class RecoveryFact : std::uint8_t {kExpressions,kFlow,kLiveness,kDemand,kInitializations,kConstants,kCopies,kStatements,kCycles,kLoopEntries};
class RecoveryFactSet {
 public:
  constexpr RecoveryFactSet(std::initializer_list<RecoveryFact> facts) {
    for(const auto fact:facts)Add(fact);
  }
  constexpr void Add(RecoveryFact fact) {bits_|=std::uint32_t{1}<<static_cast<unsigned>(fact);}
  [[nodiscard]] constexpr bool Contains(RecoveryFact fact) const {
    return (bits_&(std::uint32_t{1}<<static_cast<unsigned>(fact)))!=0;
  }
 private:
  std::uint32_t bits_=0;
};
enum class RecoveryStage {kValues,kStorage,kReadValues,kGrammar};
enum class RecoveryPassScope {kValues,kValueOrStorage,kStorage,kReadValues,kNormalization,kGrammar};
enum class RecoveryPrerequisite {kNone,kValueCleanup,kReadValueCleanup};
enum class RecoveryBarrier {kDemand,kStorage,kReadValues,kGrammar};
struct RecoveryPassContract {
  RecoveryFactSet inputs;
  RecoveryPassScope scope;
  bool preserves_demand_checkpoint=false;
  RecoveryPrerequisite prerequisite=RecoveryPrerequisite::kNone;
};
// These contracts describe semantic dependencies, never bytecode/source
// admission. Providers close dependencies lazily; no eager graph rebuild is
// introduced. Occurrence initialization is rebuilt on every projection.
[[nodiscard]] inline RecoveryPassContract PassContract(RecoveryPass pass) {
  using Fact=RecoveryFact;using Scope=RecoveryPassScope;using Prerequisite=RecoveryPrerequisite;
  switch(pass) {
    case RecoveryPass::kDeclarations:return {{Fact::kFlow},Scope::kValues,false,Prerequisite::kValueCleanup};
    case RecoveryPass::kConstants:return {{Fact::kConstants},Scope::kValues};
    case RecoveryPass::kBindingValues:return {{Fact::kConstants,Fact::kCopies},Scope::kReadValues};
    case RecoveryPass::kAliases:return {{Fact::kLiveness},Scope::kValueOrStorage,false,Prerequisite::kValueCleanup};
    // Store identity elision retains RHS completion at its occurrence.
    case RecoveryPass::kStoredResults:return {{Fact::kExpressions},Scope::kNormalization};
    // Removed definitions/initial values/bindings leave no retained reference
    // to the removed completion; other occurrence initialization is unchanged.
    case RecoveryPass::kDeadDefinitions:case RecoveryPass::kInitialValues:case RecoveryPass::kBindings:
      return {{Fact::kDemand},Scope::kNormalization};
    // A snapshot removes its own single definition/read while preserving the
    // RHS at the destination. It cannot make another producer newly dead.
    // Transport only an already established checkpoint, never create one.
    case RecoveryPass::kSnapshots:return {{Fact::kLiveness},Scope::kStorage,true};
    // Coalescing consumes current slot initialization; the next projection
    // independently re-establishes each occurrence's completed initialization.
    case RecoveryPass::kStorage:return {{Fact::kLiveness,Fact::kInitializations},Scope::kStorage};
    // Preserve mandatory evaluation at its exact occurrence; only the common
    // inert residual disappears. Final read destinations and cleanup precede it.
    case RecoveryPass::kStatementValues:return {{Fact::kStatements},Scope::kReadValues,false,Prerequisite::kReadValueCleanup};
    // Only proven inert occurrences disappear; no retained initialization moves.
    case RecoveryPass::kInertStatements:return {{Fact::kStatements},Scope::kNormalization};
    case RecoveryPass::kInertOperands:
      return {{Fact::kExpressions},Scope::kNormalization};
    // Moving a declaration into a native for group depends on the final
    // semantic roots: a later retained expression can split that group.
    case RecoveryPass::kLoopInitializers:return {{Fact::kFlow},Scope::kGrammar};
    case RecoveryPass::kLoopDeclarations:return {{Fact::kLoopEntries},Scope::kGrammar};
    // Grammar-only const spelling changes neither values nor completion.
    case RecoveryPass::kDeclarationKinds:return {{Fact::kFlow},Scope::kGrammar};
  }
  throw TreeStructureError::kOwnership;
}
[[nodiscard]] inline RecoveryFactSet RequiredFacts(RecoveryPass pass) {
  auto result=PassContract(pass).inputs;
  if (result.Contains(RecoveryFact::kStatements)) {
    result.Add(RecoveryFact::kCycles);
    result.Add(RecoveryFact::kDemand);
  }
  if(result.Contains(RecoveryFact::kConstants)||result.Contains(RecoveryFact::kCopies))result.Add(RecoveryFact::kLiveness);
  if(result.Contains(RecoveryFact::kCycles)||result.Contains(RecoveryFact::kLiveness)||result.Contains(RecoveryFact::kDemand)||
      result.Contains(RecoveryFact::kInitializations))result.Add(RecoveryFact::kFlow);
  // Flow and expressions are bootstrapped together: conservative effects ->
  // initialization proof -> refined effects. They are one provider boundary,
  // not mutually scheduled optimization passes.
  if(result.Contains(RecoveryFact::kFlow)||result.Contains(RecoveryFact::kExpressions)) {
    result.Add(RecoveryFact::kFlow);result.Add(RecoveryFact::kExpressions);result.Add(RecoveryFact::kLoopEntries);
  }
  return result;
}
[[nodiscard]] inline RecoveryDomains ReadDomains(RecoveryPass pass) {
  using D=RecoveryDomain;
  // All semantic facts currently use the joint provider. Partial graph
  // invalidation is not claimed: a change to any of these domains can affect
  // its executable edges, initialization, names and value/effect proofs.
  RecoveryDomains result{D::kValues,D::kExecution,D::kDefinitions,D::kStorage,D::kNames};
  switch(pass) {
    case RecoveryPass::kDeclarations:case RecoveryPass::kInitialValues:
    case RecoveryPass::kStorage:case RecoveryPass::kLoopInitializers:case RecoveryPass::kLoopDeclarations:
    case RecoveryPass::kDeclarationKinds:result.Add({D::kGrammar});break;
    case RecoveryPass::kConstants:case RecoveryPass::kBindingValues:
    case RecoveryPass::kAliases:case RecoveryPass::kStoredResults:
    case RecoveryPass::kDeadDefinitions:case RecoveryPass::kBindings:
    case RecoveryPass::kSnapshots:case RecoveryPass::kStatementValues:
    case RecoveryPass::kInertStatements:case RecoveryPass::kInertOperands:break;
  }
  return result;
}
[[nodiscard]] inline RecoveryFactSet RetainedFacts(RecoveryPass pass) {
  // Only proposal/trial owners require space in addition to current analysis.
  // Pure consumers can share cached products across a no-op without evicting
  // each other's inputs. Retention grants no permission to query another fact:
  // RequireFact still checks RequiredFacts, and every commit invalidates all.
  switch(pass) {
    case RecoveryPass::kDeclarations:case RecoveryPass::kAliases:
    case RecoveryPass::kSnapshots:case RecoveryPass::kStorage:
    case RecoveryPass::kLoopInitializers:case RecoveryPass::kLoopDeclarations:case RecoveryPass::kDeclarationKinds:
      return RequiredFacts(pass);
    case RecoveryPass::kConstants:case RecoveryPass::kBindingValues:
    case RecoveryPass::kStoredResults:case RecoveryPass::kDeadDefinitions:
    case RecoveryPass::kInitialValues:case RecoveryPass::kBindings:
    case RecoveryPass::kStatementValues:case RecoveryPass::kInertStatements:
    case RecoveryPass::kInertOperands:
      using Fact=RecoveryFact;
      return {Fact::kExpressions,Fact::kFlow,Fact::kLiveness,Fact::kDemand,
          Fact::kInitializations,Fact::kConstants,Fact::kCopies,Fact::kStatements,Fact::kCycles,Fact::kLoopEntries};
  }
  throw TreeStructureError::kOwnership;
}
// These are the pass's permitted outputs, checked against the journal of
// actual field edits. Inputs and invalidation are separate contracts.
[[nodiscard]] inline RecoveryDomains WritableDomains(RecoveryPass pass) {
  using D=RecoveryDomain;
  switch(pass) {
    case RecoveryPass::kConstants:return {D::kValues};
    case RecoveryPass::kBindingValues:return {D::kValues,D::kNames};
    case RecoveryPass::kInitialValues:return {D::kDefinitions,D::kNames};
    case RecoveryPass::kDeclarationKinds:return {D::kGrammar};
    case RecoveryPass::kStorage:case RecoveryPass::kAliases:
      return {D::kValues,D::kExecution,D::kDefinitions,D::kStorage,D::kNames,D::kGrammar};
    case RecoveryPass::kLoopDeclarations:
      return {D::kValues,D::kExecution,D::kDefinitions,D::kNames,D::kGrammar};
    case RecoveryPass::kDeclarations:case RecoveryPass::kLoopInitializers:case RecoveryPass::kStoredResults:
    case RecoveryPass::kDeadDefinitions:case RecoveryPass::kBindings:
    case RecoveryPass::kSnapshots:case RecoveryPass::kStatementValues:
    case RecoveryPass::kInertStatements:case RecoveryPass::kInertOperands:
      return {D::kValues,D::kExecution,D::kDefinitions,D::kNames};
  }
  throw TreeStructureError::kOwnership;
}
[[nodiscard]] inline bool RecoveryPassAllowed(RecoveryPass pass,RecoveryStage stage) {
  using Stage=RecoveryStage;
  switch(PassContract(pass).scope) {
    case RecoveryPassScope::kValues:return stage==Stage::kValues;
    case RecoveryPassScope::kValueOrStorage:return stage==Stage::kValues||stage==Stage::kStorage;
    case RecoveryPassScope::kStorage:return stage==Stage::kStorage;
    case RecoveryPassScope::kReadValues:return stage==Stage::kReadValues;
    case RecoveryPassScope::kNormalization:return stage!=Stage::kGrammar;
    case RecoveryPassScope::kGrammar:return stage==Stage::kGrammar;
  }
  throw TreeStructureError::kOwnership;
}
struct ProjectionRevision {std::uint64_t value=0;};
class RecoverySchedule {
 public:
  [[nodiscard]] ProjectionRevision Revision() const {return revision_;}
  [[nodiscard]] RecoveryStage CurrentStage() const {RequireIdle();return stage_;}
  void RequireAnalysis() const {RequireTree(phase_!=Phase::kCommit,TreeStructureError::kOwnership);}
  void RequireCurrent(ProjectionRevision revision) const {
    RequireAnalysis();RequireTree(revision.value==revision_.value,TreeStructureError::kOwnership);
  }
  void RequireFact(RecoveryFact fact) const {
    RequireAnalysis();
    if(active_)RequireTree(RequiredFacts(*active_).Contains(fact),TreeStructureError::kOwnership);
    else RequireTree(stage_==Stage::kGrammar&&(fact==RecoveryFact::kExpressions||fact==RecoveryFact::kFlow||fact==RecoveryFact::kLoopEntries),TreeStructureError::kOwnership);
  }
  // Return one dependency owner, never execute or mutate a plan here. The
  // runner completes it against current facts before asking again. Cleanup
  // advances through its three independent owners; read values precede cleanup.
  // This finite prerequisite graph is not a whole-function fixed-point loop.
  [[nodiscard]] std::optional<RecoveryPass> Prerequisite(RecoveryPass pass) const {
    RequireIdle();RequireScope(pass);
    if(const auto pending=PendingCleanup();pending&&*pending!=pass)return pending;
    const auto requirement=PassContract(pass).prerequisite;
    if(requirement==RecoveryPrerequisite::kReadValueCleanup&&!binding_values_complete_)return RecoveryPass::kBindingValues;
    if((requirement==RecoveryPrerequisite::kReadValueCleanup||
        (requirement==RecoveryPrerequisite::kValueCleanup&&stage_==Stage::kValues))&&DemandCleanupNeeded())
      return RecoveryPass::kDeadDefinitions;
    return {};
  }
  [[nodiscard]] std::optional<RecoveryPass> Prerequisite(RecoveryBarrier barrier) const {
    RequireIdle();RequireBarrier(barrier);
    if(const auto pending=PendingCleanup())return pending;
    if(barrier==RecoveryBarrier::kReadValues&&!snapshot_complete_)return RecoveryPass::kSnapshots;
    if(barrier==RecoveryBarrier::kGrammar&&!binding_values_complete_)return RecoveryPass::kBindingValues;
    if(DemandCleanupNeeded())return RecoveryPass::kDeadDefinitions;
    return {};
  }
  void Arrive(RecoveryBarrier barrier) {
    RequireTree(!Prerequisite(barrier),TreeStructureError::kOwnership);
    switch(barrier) {
      case RecoveryBarrier::kDemand:break;
      case RecoveryBarrier::kStorage:EnterStorage();break;
      case RecoveryBarrier::kReadValues:EnterReadValues();break;
      case RecoveryBarrier::kGrammar:EnterGrammar();break;
    }
  }
  void Start(RecoveryPass pass) {
    RequireIdle();RequireScope(pass);
    RequireTree(cleanup_==Cleanup::kIdle||
        (cleanup_==Cleanup::kInitialValues&&pass==RecoveryPass::kInitialValues)||
        (cleanup_==Cleanup::kBindings&&pass==RecoveryPass::kBindings),TreeStructureError::kOwnership);
    if(pass==RecoveryPass::kInitialValues)RequireTree(cleanup_==Cleanup::kInitialValues,TreeStructureError::kOwnership);
    if(pass==RecoveryPass::kBindings)RequireTree(cleanup_==Cleanup::kBindings,TreeStructureError::kOwnership);
    const auto requirement=PassContract(pass).prerequisite;
    if(requirement==RecoveryPrerequisite::kValueCleanup&&stage_==Stage::kValues)
      RequireTree(!DemandCleanupNeeded(),TreeStructureError::kOwnership);
    if(requirement==RecoveryPrerequisite::kReadValueCleanup)
      RequireTree(binding_values_complete_&&!DemandCleanupNeeded(),TreeStructureError::kOwnership);
    active_=pass;before_=revision_;changes_={};phase_=Phase::kAnalysis;
  }
  // A stable attempt is specific to its semantic input domains. Stage changes
  // restrict legal passes, but do not change a pass's equations or invalidate
  // unchanged inputs. Preserve their certificates across those barriers.
  // The runner still executes Start/Finish so dependency checkpoints advance.
  [[nodiscard]] bool AlreadyStable() const {
    RequireTree(phase_==Phase::kAnalysis&&active_,TreeStructureError::kOwnership);
    const auto& stable=stable_[static_cast<std::size_t>(*active_)];
    return stable&&epochs_.Same(*stable,ReadDomains(*active_));
  }
  // First commit invalidates all versioned facts before any plan write. Further
  // writes belong to the same atomic batch; reading facts is forbidden until
  // Finish. The caller owns proposal IDs, never borrowed analysis references.
  [[nodiscard]] bool Commit(RecoveryDomains changes) {
    RequireTree(active_&&(phase_==Phase::kAnalysis||phase_==Phase::kCommit)&&!changes.Empty(),TreeStructureError::kOwnership);
    RequireTree(WritableDomains(*active_).Contains(changes),TreeStructureError::kOwnership);
    epochs_.Advance(changes,changes_);changes_.Add(changes);
    if(phase_==Phase::kCommit)return false;
    RequireTree(revision_.value<std::numeric_limits<std::uint64_t>::max(),TreeStructureError::kResourceLimit);
    const bool transport=PassContract(*active_).preserves_demand_checkpoint&&
        demand_checkpoint_&&demand_checkpoint_->value==revision_.value;
    ++revision_.value;phase_=Phase::kCommit;
    if(transport)demand_checkpoint_=revision_;
    return true;
  }
  [[nodiscard]] bool Finish() {
    RequireTree(active_.has_value(),TreeStructureError::kOwnership);
    // Only the complete ordered group can publish a demand checkpoint. A
    // caller cannot mark a dirty projection clean by hand or skip one owner.
    if(*active_==RecoveryPass::kDeadDefinitions)cleanup_=Cleanup::kInitialValues;
    else if(*active_==RecoveryPass::kInitialValues)cleanup_=Cleanup::kBindings;
    else if(*active_==RecoveryPass::kBindings){cleanup_=Cleanup::kIdle;demand_checkpoint_=revision_;}
    // A consumer checkpoint records its completed attempt, never a reusable
    // analysis result. Its own edits do not create a scheduling self-loop;
    // later projection commits make the downstream boundary reconsider it.
    if(*active_==RecoveryPass::kSnapshots)snapshot_complete_=true;
    if(*active_==RecoveryPass::kBindingValues)binding_values_complete_=true;
    const bool changed=revision_.value!=before_.value;
    if(!changed)stable_[static_cast<std::size_t>(*active_)]=epochs_;
    active_.reset();phase_=Phase::kIdle;return changed;
  }
  void EnterStorage() {
    RequireIdle();RequireTree(cleanup_==Cleanup::kIdle&&stage_==Stage::kValues&&!DemandCleanupNeeded(),TreeStructureError::kOwnership);
    stage_=Stage::kStorage;
  }
  // Read-only value substitution waits for storage/snapshot destinations.
  // Cross-stage semantic changes reopen earlier consumers explicitly; their
  // proofs see occurrence-owned substitutions in the rebuilt common model.
  void EnterReadValues() {
    RequireIdle();RequireTree(cleanup_==Cleanup::kIdle&&stage_==Stage::kStorage&&snapshot_complete_&&!DemandCleanupNeeded(),TreeStructureError::kOwnership);
    stage_=Stage::kReadValues;
  }
  // Later occurrence/control edits may expose an earlier candidate. Reopen
  // only on a stale semantic input certificate. Existing no-op epochs survive
  // the back-edge; scope/cleanup checks still run before every consumer.
  [[nodiscard]] bool ReopenSemanticInputs() {
    RequireIdle();RequireTree(stage_==Stage::kReadValues&&cleanup_==Cleanup::kIdle&&!DemandCleanupNeeded(),TreeStructureError::kOwnership);
    for(std::size_t i=0;i<stable_.size();++i) {
      const auto pass=static_cast<RecoveryPass>(i);
      if(PassContract(pass).scope==RecoveryPassScope::kGrammar)continue;
      if(!stable_[i]||!epochs_.Same(*stable_[i],ReadDomains(pass))) {
        stage_=Stage::kValues;return true;
      }
    }
    return false;
  }
  void EnterGrammar() {
    RequireIdle();RequireTree(cleanup_==Cleanup::kIdle&&stage_==Stage::kReadValues&&binding_values_complete_&&!DemandCleanupNeeded(),TreeStructureError::kOwnership);
    stage_=Stage::kGrammar;
  }
  [[nodiscard]] bool DemandCleanupNeeded() const {
    RequireIdle();return !demand_checkpoint_||demand_checkpoint_->value!=revision_.value;
  }

 private:
  enum class Phase {kIdle,kAnalysis,kCommit};
  using Stage=RecoveryStage;
  enum class Cleanup {kIdle,kInitialValues,kBindings};
  [[nodiscard]] std::optional<RecoveryPass> PendingCleanup() const {
    switch(cleanup_) {
      case Cleanup::kIdle:return {};
      case Cleanup::kInitialValues:return RecoveryPass::kInitialValues;
      case Cleanup::kBindings:return RecoveryPass::kBindings;
    }
    throw TreeStructureError::kOwnership;
  }
  void RequireScope(RecoveryPass pass) const {
    RequireTree(RecoveryPassAllowed(pass,stage_),TreeStructureError::kOwnership);
  }
  void RequireBarrier(RecoveryBarrier barrier) const {
    switch(barrier) {
      case RecoveryBarrier::kDemand:RequireTree(stage_!=Stage::kGrammar,TreeStructureError::kOwnership);break;
      case RecoveryBarrier::kStorage:RequireTree(stage_==Stage::kValues,TreeStructureError::kOwnership);break;
      case RecoveryBarrier::kReadValues:
        RequireTree(stage_==Stage::kStorage,TreeStructureError::kOwnership);break;
      case RecoveryBarrier::kGrammar:RequireTree(stage_==Stage::kReadValues,TreeStructureError::kOwnership);break;
    }
  }
  void RequireIdle() const {RequireTree(phase_==Phase::kIdle,TreeStructureError::kOwnership);}
  // One bounded input-domain stamp per typed pass, independent of function size.
  std::array<std::optional<RecoveryEpochs>,
      static_cast<std::size_t>(RecoveryPass::kDeclarationKinds)+1> stable_{};
  Phase phase_=Phase::kIdle;
  Stage stage_=Stage::kValues;
  Cleanup cleanup_=Cleanup::kIdle;
  bool binding_values_complete_=false;
  std::optional<RecoveryPass> active_;
  ProjectionRevision revision_,before_;
  RecoveryEpochs epochs_;
  RecoveryDomains changes_;
  std::optional<ProjectionRevision> demand_checkpoint_;
  bool snapshot_complete_=false;
};
}
#endif

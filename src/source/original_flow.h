// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_ORIGINAL_FLOW_H_
#define ABCD_SOURCE_ORIGINAL_FLOW_H_
#include "tree_checks.h"
#include "packed_columns.h"
#include "object_installation_ports.h"
#include "object_rest_surface.h"
#include "abcd/analysis/value_ir.h"
#include "truth_domains.h"
#include "cell_plan.h"
#include "member_update.h"
#include "cell_parameter_default.h"
#include "for_in_emission.h"
#include "for_of_emission.h"
#include "iterator_continuation.h"
#include "abcd/analysis/exception_regions.h"
#include <array>
#include <memory>
#include <utility>
namespace abcd::source {
struct OriginalTemplates;
struct NamedTdzConstant;
class ClassInnerScopeProof;
enum class ClassInitializationPortKind : std::uint8_t {
  kClassInnerInitialize,
  kStaticInitializeBefore,
  kStaticInitializeCommit,
  kPublicPublish,
  kCompletedClass
};
struct OriginalClassInitializationPort {
  ClassInitializationPortKind kind;
  analysis::OpId operation;
  analysis::OriginId origin;
  std::optional<analysis::UseId> use;
  std::optional<analysis::ValueId> value;
  bool operator==(const OriginalClassInitializationPort&) const = default;
};
struct OriginalClassInitialization {
  ExprId expression;
  std::shared_ptr<const ClassInnerScopeProof> certificate;
  std::vector<OriginalClassInitializationPort> ports;
};
struct TreeFlow;
struct OriginalConcurrentNotification {
  analysis::OpId notification,returned;
  analysis::UseId value;
  StmtId statement;
  AnchorId anchor;
  bool operator==(const OriginalConcurrentNotification&)const=default;
};
// Checked native ports retain raw Commit identities, never fabricated ExprIds.
struct OriginalEnumeration {
  ForInEventPair original;
  StmtId statement;
  ExprId object;
  SymbolId key;
  ScopeId scope;
  EnumerationException acquisition;
  analysis::EdgeId success, exhausted;
  // Explicit breaks leave this scope and bypass the exhaustion-only tail.
  std::optional<StmtId> exhaustion_scope;
  std::optional<StmtId> single_pass_break;
};
struct OriginalEnumerationExit {StmtId statement; std::uint32_t loop; LoopTransferKind kind; TreeOriginId origin;};
struct OriginalEnumerationInput { std::uint32_t loop; analysis::UseId use; ExprId expression; };

// Allocation sites identify dynamic cell families, not one scalar value or
// one invocation's unit. The verified declaration and source scope are kept
// separate: scope entry allocates a source unit, declaration initializes it.
struct OriginalCellActivation {
  analysis::OpId operation;
  // Eager declarations share an explicit success marker. A verified deferred
  // declaration uses its projected scope's reset for observed cell identity.
  std::optional<StmtId> marker;
  auto operator<=>(const OriginalCellActivation&)const=default;
};
struct OriginalCellBinding {
  // Resolved in environments, after the allocation's successful transition.
  // Consumers no longer reconstruct an EnvironmentId from an allocation OpId.
  analysis::LexicalBinding storage;
  SymbolId binding;
  ScopeId scope;
  std::optional<StmtId> declaration;
  // Independently verified success occurrence, separate from EnvironmentId.
  std::optional<OriginalCellActivation> activation;
};
struct OriginalCellReference {CellId cell;CellAccessKind kind;ExprId expression;};
struct OriginalCells {
  std::vector<OriginalCellBinding> bindings; // CellId indexed.
  std::vector<std::optional<OriginalCellReference>> references; // OpId indexed.
  // Successful, unobserved local writes discharged by the verified evaluation.
  // Retain original OpIds for the independent raw-instruction store census.
  std::vector<analysis::OpId> unobserved_stores;
};
// Source-only carry storage. Populated by the independent allocation, loop
// and use verifier. `cells->bindings[cell]` owns the captured local symbol.
struct OriginalCarriedSlot {
  CellId cell;
  SymbolId pending;
  StmtId loop;
  StmtId declaration;
  std::uint32_t ordinal = 0;
  bool operator==(const OriginalCarriedSlot&) const = default;
};
struct OriginalCarriedSeed {
  CellId cell;
  analysis::OpId allocation;
  StmtId statement;
  bool operator==(const OriginalCarriedSeed&) const = default;
};
enum class OriginalCarriedAccessKind : std::uint8_t {
  kLoad, kStore, kSnapshot, kRestore, kGuard
};
struct OriginalCarriedAccess {
  OriginalCarriedAccessKind kind;
  CellId cell;
  ExprId expression;
  SymbolId binding;
  std::optional<analysis::OpId> load;
  std::shared_ptr<const NamedTdzConstant> name;
  bool pending = false;
  bool operator==(const OriginalCarriedAccess&) const = default;
};
inline const OriginalCarriedSlot* FindCarriedSlot(
    std::span<const OriginalCarriedSlot> slots, CellId cell) {
  const auto found = std::lower_bound(slots.begin(), slots.end(), cell,
      [](const OriginalCarriedSlot& slot, CellId id) { return slot.cell < id; });
  return found != slots.end() && found->cell == cell ? &*found : nullptr;
}
struct OriginalResultDefinition {
  analysis::OpId operation;
  analysis::ValueId value;
  // The checked write operand can enclose another commit of the same result.
  ExprId operand;
};
struct OriginalPhiDefinition {analysis::ValueId value;analysis::IncomingKey incoming;};
struct OriginalSavedDefinition {
  analysis::ValueOperand operand;
  std::variant<analysis::OpId,analysis::IncomingKey> placement;
};
struct OriginalStageCoverage {
  ExprId assignment, root;
  std::optional<analysis::OpId> entry;  // Absent for a save at invocation.
  analysis::OpId operation;
  analysis::EdgeId edge;
  analysis::WorkBlockId handler;
  bool after_operands = false;
};
struct OriginalCloseStageCoverage {
  ControlId unit;
  ExprId assignment;
  // The Before port may belong to a composed expression covering this unit.
  std::optional<analysis::OpId> entry;
};
// The verified native yield wrapper clears its private RETURN flag, then
// rethrows the same caught value. An edited projection must retain these
// occurrences before borrowing the wrapper's outer exception destination.
struct OriginalYieldThrowRelay {
  StmtId wrapper, handler;
  // Routing syntax owns only the wrapper, resets, rethrow and guard. The
  // operand and the RETURN cleanup keep their independent source ownership.
  std::array<StmtId, 12> statements;
  std::array<ExprId, 7> expressions;
  SymbolId flag, caught;
};
struct OriginalForwardedStageCoverage { ThrowCopies placement; ExprId assignment; };
struct OriginalEnumerationSteps {
  LoopStepStages plan;
  std::vector<ExprId> assignments, setup_assignments;
};
struct OriginalCatchDefinition {analysis::ValueId value;analysis::WorkBlockId handler;};
// The verified catch clause owns this raw Catch definition. Its block names
// the exception-phase entry; its source body allocates a unit on each visit.
struct OriginalCatchBinding {analysis::ValueId value;analysis::WorkBlockId handler;StmtId body;};
// These are checked source commits of raw results/contributions, not dynamic
// SSA value equality. Stage/cycle saves preserve an operand; phi copies supply
// an incoming contribution; a catch commit publishes the staged contribution.
struct OriginalSourceDefinition {
  std::variant<OriginalResultDefinition,OriginalPhiDefinition,
      OriginalSavedDefinition,OriginalCatchDefinition> origin;
  SymbolId binding;
  ExprId input;
};
// Source arenas contain many reads and control nodes with no definition.
// Keep direct site lookup and allocate proof rows only for actual writes.
// Consumers borrow rows after the table has finished growing.
template <class Site>
class OriginalDefinitions {
 public:
  OriginalDefinitions() = default;
  explicit OriginalDefinitions(std::size_t sites) : sites_(sites) {}

  std::size_t size() const { return sites_; }
  bool empty() const { return sites_ == 0; }
  const OriginalSourceDefinition* Find(Site site) const {
    if (site.value >= indices_.size() || !indices_[site.value]) return nullptr;
    return &rows_[indices_[site.value] - 1];
  }
  // Only the frozen table can certify a dense row identity. A matching
  // site in an independently built projection is insufficient.
  std::optional<std::size_t> RowIndex(Site site, const OriginalSourceDefinition& expected) const {
    if (Find(site) != &expected) return {};
    return indices_[site.value] - 1;
  }
  std::size_t RowCount() const { return rows_.size(); }
  OriginalSourceDefinition* Find(Site site) {
    return const_cast<OriginalSourceDefinition*>(std::as_const(*this).Find(site));
  }
  void Store(Site site, OriginalSourceDefinition definition) {
    RequireTree(site.value < sites_, TreeStructureError::kOwnership);
    if (auto* current = Find(site)) {
      *current = std::move(definition);
      return;
    }
    if (indices_.empty()) indices_.resize(sites_);
    if (rows_.size() == rows_.capacity()) {
      const auto old = rows_.capacity();
      const auto wanted = old ? old + std::min(old, sites_ - old) : 1;
      rows_.reserve(wanted);
    }
    RequireTree(rows_.size() < std::numeric_limits<std::uint32_t>::max(),
        TreeStructureError::kResourceLimit);
    rows_.push_back(std::move(definition));
    indices_[site.value] = static_cast<std::uint32_t>(rows_.size());
  }

 private:
  std::size_t sites_ = 0;
  std::vector<std::uint32_t> indices_;
  std::vector<OriginalSourceDefinition> rows_;
};
enum class OriginalStatementKind : std::uint8_t {kNormal,kReturn,kThrow};
enum class OriginalControlKind : std::uint8_t {kPredicate,kTruthSelection,kNullishSelection};
// A checked control input occurrence, not the selected value or an executable
// operation on the enclosing expression. Folded pure tests keep this semantic
// relation without lending their Boolean domains to the selection's result.
struct OriginalControlInput {ExprId expression;OriginalControlKind kind;std::optional<PureTruthTest> test;};
// The verified initialization proof excludes Hole in this captured load value.
// This guard has no native action; later reads of the same cell are not its input.
struct OriginalInitializedGuard {analysis::OpId load;analysis::ValueId value;};
// ToNumeric is an identity on an already-proven Number. No physical source
// conversion is invented; every recovery retains the exact input occurrence.
struct OriginalNumberIdentity { analysis::UseId input; ExprId expression; };
struct OriginalActionRegionId {
  std::uint32_t value;
  auto operator<=>(const OriginalActionRegionId&)const=default;
};
// A verified composition implements ONE native action. Only its entry and
// successful exit have physical source boundaries; internal VM states (such
// as a pre-guard Hole) must never masquerade as completed language values.
// The adapter proves membership/order and the native binding reference once.
enum class OriginalReadKind : std::uint8_t { kModule, kCapture, kCarriedCapture, kInitializerReceiver };
struct OriginalActionRegion {
  ExprId expression;
  analysis::OpId entry, exit, result;
  std::optional<SymbolId> reference;
  std::optional<analysis::WorkBlockId> commit;
  OriginalReadKind kind = OriginalReadKind::kModule;
};
using OriginalWriteSite=std::variant<ExprId,StmtId>;
enum class OriginalCompletionBoundary : std::uint8_t { kProjectedResult, kIntrinsicAction, kInvocationBinding, kUnmodeled };
// Original operations retain phase effects and success-only results, without
// copying opcode variants or interpreting them a second time in recovery.
struct OriginalDerivedBindingRange {
  std::uint32_t first, count;
};
enum class ConcurrentAsyncOperation : std::uint8_t;
// Most operations need none of these operand correspondences. They can
// coexist, so a single mutually exclusive variant would lose evidence.
struct OriginalOperandFacts {
  // A literal's checked own definition belongs to its property occurrence,
  // not the enclosing allocation or the expression producing the stored value.
  std::optional<PropertyId> intrinsic_property;
  // Native invocation binding creates this value, before body evaluation.
  // Its later read is a value correspondence, never the allocation's physical
  // Before/Commit. The callable owner has verified hoisting/frame ownership.
  std::optional<ParameterId> invocation_parameter;
  std::optional<OriginalInitializedGuard> initialized_guard;
  std::optional<ExprId> derived_construction;
  std::optional<OriginalDerivedBindingRange> derived_binding;
  std::optional<OriginalNumberIdentity> number_identity;
  // A verified class installation may have an exception edge before native
  // class evaluation completes. It has no independent source result or phase.
  std::optional<analysis::OpId> class_member_owner;
};

// Reading a missing proof never allocates. A copied flow must remain
// independent when its facts are edited.
class OriginalEvidence {
 public:
  OriginalEvidence() = default;
  OriginalEvidence(OriginalEvidence&&) noexcept = default;
  OriginalEvidence& operator=(OriginalEvidence&&) noexcept = default;
  OriginalEvidence(const OriginalEvidence& other)
      : facts_(other.facts_ ? std::make_unique<OriginalOperandFacts>(*other.facts_) : nullptr) {}
  OriginalEvidence& operator=(const OriginalEvidence& other) {
    if (this != &other) *this = OriginalEvidence(other);
    return *this;
  }
  const OriginalOperandFacts& Read() const {
    static constexpr OriginalOperandFacts empty{};
    return facts_ ? *facts_ : empty;
  }
  OriginalOperandFacts& Edit() {
    if (!facts_) facts_ = std::make_unique<OriginalOperandFacts>();
    return *facts_;
  }

 private:
  std::unique_ptr<OriginalOperandFacts> facts_;
};

struct OriginalOperation {
  analysis::WorkBlockId block;
  analysis::UseId first_use;
  std::uint32_t use_count;
  std::optional<analysis::ValueId> result;
  analysis::LanguageEffect normal, before_throw;
  analysis::ExceptionalCompletion exceptional;
  analysis::ValueLife life;
  analysis::OriginId origin;
  std::optional<ExprId> expression;
  std::optional<StmtId> statement;
  // Published by operand verification only when the source value equals this
  // result. A shared origin/control anchor is not a result identity: native
  // selections can cover a Boolean conversion while returning an object.
  std::optional<ExprId> result_expression;
  // Raw operation effects bound this native intrinsic action. The source
  // adapter applies the bound only to evaluation, never to separate operand,
  // reference-preparation or declarative-writeback phases.
  std::optional<ExprId> intrinsic_expression;
  // Creation success precedes evaluating an aggregate's property values.
  // Result identity is retained separately; it cannot move the raw Commit to
  // the end of an enclosing source projection.
  OriginalCompletionBoundary completion = OriginalCompletionBoundary::kProjectedResult;
  // Flow verification owns the native statement; operand verification owns
  // its completion payload. This is not the returned/thrown value's action.
  std::optional<OriginalStatementKind> statement_kind;
  std::optional<OriginalControlInput> control;
  // The checked evaluation plan discharged this initialized, unobserved read.
  bool elided_carried_load = false;
  // An unguarded read of this creation's initialized incoming lexical cell.
  bool initialized_capture_read = false;
  bool derived_return = false;
  // Physical binding write verified at this source commit. A numeric staging
  // save has a definition correspondence but is not the conversion's write.
  std::optional<OriginalWriteSite> write;
  bool forwarding_throw = false;
  // Lexical scope exit (poplexenv). Inside a forwarded cleanup handler it is
  // not a source effect; anywhere else its environment write stays ordinary.
  bool scope_pop = false;
  std::optional<analysis::EnumerationAction> enumeration;
  // Verified length/read or numeric advance of a private array initializer.
  bool private_array_cursor = false;
  // The verified callable/receiver projection discharges this check on every
  // execution. The raw guard and its handler edge retain their identities.
  bool initialized_receiver_check = false;
  ConcurrentAsyncOperation concurrent_async{};
  OriginalEvidence evidence;
};
// Operand evidence stays occurrence-specific. Never join it with operation
// result domains: predicates and completion operands can share source anchors.
struct OriginalInput {
  ExprId expression;
  analysis::ValueOperand operand, resolved;
  std::optional<analysis::UseId> occurrence;
};
struct OriginalInputRange {std::size_t first=0,count=0;};
// Owned by the same immutable prepared tree/flow. A conditional input product,
// never a certificate for an arbitrary mutated tree. Source-only initializers,
// binding activations and recovery projections are added by the common adapter.
struct OriginalExceptionRegion {
  analysis::InstructionRange body, handler;
};
// Invocation-only input is retained separately from the initialized-formal
// residual. Raw argument and body entry are different value identities.
struct OriginalParameterFunction {
  FunctionOwnerId child;
  std::vector<SymbolId> captures;
};
struct OriginalParameterLiteral {
  // Pool strings have already been resolved by the signature adapter. Retain
  // the text so subsequent tree projections cannot replace its contents.
  std::optional<std::u16string> text;
};
struct OriginalParameterDefault {
  CellParameterDefault proof;
  ExprId initializer;
  SymbolId parameter;
  std::variant<SymbolId, OriginalParameterFunction, AggregateKind, OriginalParameterLiteral> source;
};
struct OriginalParameterDefaults {
  std::shared_ptr<const analysis::ValueProgram> input;
  std::uint32_t formal_count = 0, length = 0;
  std::vector<OriginalParameterDefault> entries;
  // Entry indices ordered by original creation OpId; immutable after verification.
  std::vector<std::size_t> creation_entries;
};
struct OriginalIterationInput { IteratorProtocolId protocol; analysis::UseId use; ExprId expression; };
// Immutable facts transferred only after fresh TreeFlow and operand checks.
// Protocol results retain VM identity, never an expression standing for an iterator.
struct OriginalCloseMember { IteratorProtocolId protocol; CloseMemberRole role; };
struct OriginalEnclosingTransfer {
  ControlId close;
  StmtId action, target;
  TreeOriginId origin;
  LoopTransferKind kind;
};
struct OriginalIterationBinding {
  SymbolId target;
  ExprId iterable;
  StmtId body;
  TreeOriginId origin;
  std::optional<StmtId> exhaustion_scope;
};
struct OriginalRetainedCloseReturn {
  ControlId close;
  StmtId wrapper, statement, guard, cleanup;
  analysis::OpId terminal;
  bool shared_rethrow = false;
};
struct OriginalYieldClose {
  ExprId expression;
  ForOfYieldReturn route;
};
struct OriginalDelegateClose {
  ExprId expression;
  ForOfDelegateReturn route;
};
struct OriginalIterations {
  std::shared_ptr<const SinglePassScopes> single_pass_facts;
  std::optional<IteratorContinuationFacts> continuation_facts;
  ForOfEmissionView view;
  std::vector<ExprId> step_assignments, step_setup_assignments;
  ForOfEvents events;
  // Indexed by original exception node. A work block refers to this row through
  // its existing phase origin, including after projection changes block IDs.
  std::vector<std::optional<OriginalCloseMember>> raw_close_members;
  std::vector<ForOfLoop> loops;
  std::vector<analysis::ValueId> input_values;
  std::vector<ForOfKeyPhi> phis;
  std::vector<OriginalIterationBinding> bindings;
  std::vector<StmtId> break_scopes;
  std::vector<std::optional<IteratorProtocolId>> binding_values;
  std::vector<std::optional<ForOfMember>> operations, values;
  std::vector<StmtId> statements;
  std::vector<std::optional<StmtId>> closes;
  std::vector<OriginalEnclosingTransfer> enclosing_transfers;
  std::vector<OriginalRetainedCloseReturn> retained_returns;
  std::vector<OriginalYieldClose> yield_returns;
  std::vector<OriginalDelegateClose> delegate_returns;
  std::vector<OriginalIterationInput> inputs;
  std::vector<OriginalEnumerationExit> exits;
};
// Iterator-only retained evidence stays cold: ordinary methods must not pay
// its growing header. Value copies retain the old optional's mutation isolation;
// production retention moves the prepaid payload, like the other owned vectors.
class OriginalIteratorStorage {
 public:
  OriginalIteratorStorage() = default;
  OriginalIteratorStorage(const OriginalIteratorStorage& other)
      : value_(other.value_ ? std::make_unique<OriginalIterations>(*other.value_) : nullptr) {}
  OriginalIteratorStorage& operator=(const OriginalIteratorStorage& other) {
    if (this != &other) { OriginalIteratorStorage copy(other); value_.swap(copy.value_); }
    return *this;
  }
  OriginalIteratorStorage(OriginalIteratorStorage&&) noexcept = default;
  OriginalIteratorStorage& operator=(OriginalIteratorStorage&&) noexcept = default;
  explicit operator bool() const { return bool(value_); }
  bool has_value() const { return bool(value_); }
  OriginalIterations& operator*() { return *value_; }
  const OriginalIterations& operator*() const { return *value_; }
  OriginalIterations* operator->() { return value_.get(); }
  const OriginalIterations* operator->() const { return value_.get(); }
  void Emplace();
 private:
  std::unique_ptr<OriginalIterations> value_;
};
struct OriginalMemberUpdate { ExprId expression; MemberMutationProof proof; MemberMutationExpr syntax; };
// Operand verification couples the original conversion and arithmetic to one
// private native update. Its two physical completions are not interchangeable.
enum class NumericReadOrder : std::uint8_t { kOriginalSchedule, kSourceWriteback };
struct OriginalNumericUpdate {
  analysis::OpId conversion, update;
  ExprId expression;
  UpdateExpr syntax;
  NumericReadOrder reads;
};
struct OriginalSuperReceiver {
  ExprId property;
  ExprId base;
  analysis::UseId occurrence;
};
// A verified occurrence belongs to an operation or a phi. Only operations
// can carry an input read and only phis can carry an incoming edge. Keep
// the editable graph independent so it can still represent invalid edits.
struct OriginalUse {
  analysis::ValueOperand operand;
  decltype(analysis::OperandUse::owner) owner;
  std::variant<std::monostate, analysis::InputRead, analysis::IncomingKey> source;
  std::optional<analysis::UseId> previous;
  std::optional<analysis::UseId> next;
  analysis::OperandRole role;
  analysis::ReadPurpose purpose;
  analysis::ValueLife life;

  explicit OriginalUse(const analysis::OperandUse& use)
      : operand(use.operand), owner(use.owner), previous(use.previous), next(use.next),
        role(use.role), purpose(use.purpose), life(use.life) {
    RequireTree(!use.input || !use.incoming, TreeStructureError::kOwnership);
    if (use.input) source = *use.input;
    if (use.incoming) source = *use.incoming;
  }
  const analysis::IncomingKey* Incoming() const {
    return std::get_if<analysis::IncomingKey>(&source);
  }
  const analysis::InputRead* Input() const {
    return std::get_if<analysis::InputRead>(&source);
  }
  analysis::OperandUse Expand() const {
    analysis::OperandUse use{owner, role, purpose, operand, {}, {}, previous, next, life};
    if (auto* input = Input()) use.input = *input;
    if (auto* incoming = Incoming()) use.incoming = *incoming;
    return use;
  }
};

struct OriginalFlow {
  std::shared_ptr<const PhasedParameterDefaults> phased_defaults;
  std::vector<ExprId> derived_bindings;
  // Operand verification matched the property and its base to the initialized
  // receiver at this exact original occurrence. Sorted by property expression.
  std::vector<OriginalSuperReceiver> super_receivers;
  bool requires_ark_super_keys = false;
  bool requires_ark_generator = false;
  bool requires_ark_rest_keys = false;
  std::shared_ptr<const OriginalTemplates> templates;
  std::vector<ObjectRestSurface> object_rests;
  std::vector<OriginalMemberUpdate> member_updates;
  std::vector<OriginalNumericUpdate> numeric_updates;
  std::vector<OriginalClassInitialization> class_initializations;
  OriginalIteratorStorage iterations;
  [[nodiscard]] const OriginalCloseMember* CloseMemberAt(analysis::WorkBlockId block) const {
    if (!iterations || block.value >= phases.size()) return nullptr;
    const auto node = phases[block.value].input;
    const auto& members = iterations->raw_close_members;
    if (node.value >= members.size()) return nullptr;
    const auto& member = members[node.value];
    return member ? &*member : nullptr;
  }
  std::optional<OriginalParameterDefaults> parameter_defaults;
  std::shared_ptr<const ParameterExpressionSource> parameter_expressions;
  std::vector<OriginalConcurrentNotification> notifications;
  // Synchronous completion recomputes value identity at raw notification and
  // return ports. Async correspondence needs only the original op category.
  std::vector<analysis::ValueOperation> concurrent_operations;

  RouteInputIdentity identity;
  abc::EntityOffset method;
  bool concurrent_async = false;
  analysis::IrRevision value_revision;
  analysis::CfgRevision cfg_revision;
  std::shared_ptr<const analysis::GuardedCatchEvidence> guarded_catches;
  std::shared_ptr<const analysis::EnvironmentRenewalEvidence>
      environment_renewal;
  std::vector<OriginalCarriedSlot> carried_slots;
  std::vector<OriginalCarriedSeed> carried_seeds;
  std::vector<CellId> guarded_local_slots;
  std::vector<std::optional<OriginalCarriedAccess>> carried_accesses; // OpId indexed.
  std::size_t statements=0, bindings=0;
  std::vector<OriginalExceptionRegion> exception_regions;
  std::vector<analysis::InactiveExceptionRegion> inactive_regions;
  std::vector<OriginalEnumeration> enumerations;
  std::vector<std::optional<ForInMember>> enumeration_operations;
  std::vector<std::optional<std::uint32_t>> forwarded_operations, forwarded_blocks;
  std::vector<analysis::ValueId> canonical_values;
  std::shared_ptr<const std::vector<analysis::ValueId>> enumeration_identity;
  const std::vector<analysis::ValueId>& CanonicalValues() const {
    return enumeration_identity ? *enumeration_identity : canonical_values;
  }
  std::vector<OriginalEnumerationInput> enumeration_inputs;
  std::vector<OriginalEnumerationExit> enumeration_exits;
  PackedColumn<analysis::ValueDefinition> values;
  PackedColumn<OriginalUse> uses;
  PackedColumn<OriginalOperation> operations;
  std::vector<OriginalActionRegion> action_regions;
  ObjectInstallationPorts object_installations;
  // Allocated only when compositions exist. Missing membership withdraws the
  // certificate; it cannot fall back to an individual member's effect bound.
  std::vector<std::optional<OriginalActionRegionId>> action_region_members;
  PackedColumn<analysis::WorkBlock> blocks;
  PackedColumn<analysis::WorkEdge> edges;
  // Produced by control verification at the actual decision boundary. Phased
  // branch successors belong to Commit, not to the operation's Before block.
  std::vector<std::optional<analysis::OpId>> edge_controls; // EdgeId indexed.
  PackedColumn<analysis::ValueExceptionalExit> exceptional_exits;
  // Indexed by exceptional exit, absent when all causes are unclassified.
  // This is imported semantic evidence, never inferred from printed source
  // or from an allocation-effect bit which may also accompany user callbacks.
  std::vector<analysis::ExceptionCause> exception_causes;
  PackedColumn<analysis::ValuePhaseSite> phases;
  PackedColumn<analysis::ValueOrigin> origins;
  std::vector<OriginalInput> inputs;
  PackedColumn<OriginalInputRange> input_ranges;
  OriginalDefinitions<ExprId> definitions;
  std::vector<OriginalStageCoverage> exception_stages;
  std::vector<OriginalYieldThrowRelay> yield_throw_relays;
  bool has_array_patterns = false;
  std::vector<OriginalCloseStageCoverage> close_exception_stages;
  std::vector<OriginalForwardedStageCoverage> forwarded_exception_stages;
  OriginalEnumerationSteps enumeration_steps;
  // Declaration commits have their own identity. The initializer denotes a
  // captured input, not the declarative write or its binding activation.
  OriginalDefinitions<StmtId> declarations;
  std::vector<std::optional<OriginalCatchBinding>> catches; // SymbolId indexed.
  std::optional<OriginalCells> cells;
  // The exact independently verified CellEvaluation topology. EnvironmentIds
  // stay in this immutable owner; normal_after is never a source allocation
  // point or a proof that a projected binding keeps its dynamic identity.
  std::shared_ptr<const analysis::ValueEnvironments> environments;
};
[[nodiscard]] std::shared_ptr<OriginalFlow> RetainOriginalFlow(
    const analysis::ValueProgram&,const FunctionTree&,TreeFlow&);
void CheckOriginalFlow(const FunctionTree&,const OriginalFlow&);
void VerifyInactiveOriginalRegions(const OriginalFlow&);
struct OriginalResult {
  analysis::ValueId value;
  ExprId expression;
  analysis::ValueKinds kinds;
  std::optional<analysis::WorkBlockId> commit;
  // The success boundary of a composed native action may belong to its final
  // guard, rather than to the raw producer of the guarded language value.
  std::optional<analysis::OpId> commit_owner;
};
[[nodiscard]] const OriginalActionRegion* FindOriginalActionRegion(const OriginalFlow&,analysis::OpId);
// One value-identity query for inline and stored consumers. Missing projection
// means no raw certificate, not failure of the current language expression.
[[nodiscard]] std::optional<OriginalResult> FindOriginalResult(const OriginalFlow&,analysis::OpId);
// Raw domain lookup only. Recovery decisions use the RecoveryFlow overload,
// which also requires current success/catch/control correspondence and shares
// that obligation with inline consumers. This query cannot certify a trial.
[[nodiscard]] analysis::ValueKinds OriginalDefinitionKinds(const OriginalFlow&,const OriginalSourceDefinition&);
[[nodiscard]] analysis::ValueKinds OriginalOperandKinds(const OriginalFlow&,const analysis::ValueOperand&);
}  // namespace abcd::source
#endif

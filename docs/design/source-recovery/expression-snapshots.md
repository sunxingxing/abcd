# Shared expression snapshots

The common evaluation plan owns one evaluation of a shared SSA result. A
private slot preserves its identity for later uses. An eligible eager use may
receive the assignment itself, instead of a preceding standalone assignment.
Source syntax does not define eligibility: comparisons, unary expressions,
property bases/keys, writes and call arguments use the same occurrence model.

The historical `kPredicateSnapshot` placement now denotes this general eager
use-site assignment. `TemporaryReason::kPredicateSnapshot` is a different fact:
a VM predicate lowering repeats its input and therefore needs retained storage.
Do not confuse those facts or relax the latter to allow repeated getters.

## Ownership and order

The existing verified local forest supplies original definitions, live uses and
the initial `MultipleUses` root. `DescribeEvaluation` supplies expression/eager
capability. Candidate discovery selects the earliest original local occurrence;
it does not select producer opcodes, strict comparisons or branch adjacency.
The consumer must support eager input evaluation and must not require a
reference-before-RHS or repeated-input snapshot for that occurrence.

The existing forward event-interval builder consumes operands in reverse
declared order. An effectful producer and its owned operand subtree can join
the consumer only when their interval ends at the expected event boundary.
Every other effect/environment event still contributes to that boundary. An
intervening getter, call or write therefore prevents this relocation.
Event counting uses the main forest's projection domain: independently proved
cell/module/receiver guards and folded literal/class definitions contribute no
standalone event. A staged literal definition restores its original root via
`BeforeLogicalFusion` and remains an event. Those domain proofs are still
recomputed; changing a placement cannot discharge a guard or a property write.

Independent verification reconstructs candidates and interval equations from
the current graph/plan, checks unique consumption and requires every selected
assignment to be consumed. General value-flow verification still establishes
availability, domains and original effect contracts. Failed or stale evidence
does not become permission to print source.

Normal snapshot construction runs independently of whether the function has a
phi. A subsequent logical-LHS ownership proof queries the original forest via
`BeforeLogicalFusion`; its exclusive predicate/keep-edge identity proof may
supersede the provisional snapshot. Extra observations retain the private slot.

## Nested assignment availability

A locally valid snapshot can become unavailable when its enclosing expression
is itself moved. For example, after `result = object.method(saved = input + 1)`,
`next = saved + result.length` reads `saved` before the RHS member expression.
Placing the whole call inside that RHS would move the save past its other read.
Keeping the call as a statement permits the member Reference and argument save
to remain native while preserving the actual order.

Construction now indexes the original eager occurrence forest. Each proposed
expression component owns a meldable heap of reads of its nested saved values.
Only observations outside the component constrain relocation: reads inside it
move together and are removed from the heap. A prospective snapshot must precede
the earliest remaining observation. Selecting it merges its component with the
consumer; original inline ownership is indexed before proposals. Every heap
node is an original `UseId`, introduced at most once for its selected producer.
This does not classify calls, arithmetic, getter names, register allocations or
sample identities. The existing event interval proof still decides whether the
producer and all its effects can move at all.

The implementation uses union by size with path compression and a leftist
meld heap (Knuth, *The Art of Computer Programming*, volume 3, section 5.2.3).
The independently written implementation adds no dependency or third-party
source/license. Meld and deletion follow logarithmic right spines; each original
observation is inserted and removed at most once. Storage is O(operations + uses),
and work is O((operations + uses) log(uses + 1)), charged to the existing budget.
The motivation for a meldable heap is to avoid copying every descendant's read
set on every ancestor or doing a graph walk for every shared value.

These are construction decisions, not certificates trusted by the verifier.
`UninitializedSnapshots` still reconstructs actual eager reads, and independent
verification still checks the original first-use identity, event intervals and
full value flow. The existing conservative restoration remains available when
later logical projection invalidates a selected occurrence. Existing local /
phased admission boundaries are unchanged; this does not claim all shared-value
placement or cross-control-flow assignment problems are solved.

For normal selection expressions, the first-read verifier now consumes the
selection regions already checked by logical evaluation. It enters a selected
phi at its exact consumer operand. Inside that expression it follows the
original predicate, additional decision predicates and owned arm producers.
An arm expression's original incoming edge and destination must match its
placement. The selection proofs establish path membership and effect order.
The first-read verifier checks the assignment against that operand order and
requires every attached operation to be visited. It builds one linear index
over operations and selection members with no per-value traversal.

`evaluation_plan_test` covers competing nested saves, safely moving an outer
expression, intervening effects, forged late initialization, exact work budgets,
and 1/200/201/400/800 independent and single-heap observations. Internal repeated
reads impose no external bound. The default/O0 `shared_call_arguments` fixtures
exercise generated source with receiver identity, getter/argument mutation,
coercion, shared result identity and injected throws; wrong-order/unbound-receiver/
missing-save mutants must disagree. Those are Node source-oracle checks, not Ark
execution or complete application validation.

## Source composition

The forest passes actual `UseId`s through scalar operands, calls, module stores
and native logical/conditional predicates. The exact selected use becomes an
assignment to the original private symbol; other uses remain reads. Operand
verification receives the same occurrence, checks the assignment's target and
original producer, and rejects a forged save or a changed private symbol.
For a native logical keep edge, the checked logical-left node supplies its
already evaluated result. It never executes the save again. Other selected
edges still use the ordinary private-slot proof; a producer being a snapshot
does not make every phi input a native logical-left occurrence.

A native member Reference evaluates its base once. Its suppressed VM receiver
is verified against the original property base occurrence, including a save
assignment at that occurrence. `VerifyTreeFlow` freshly verifies the evaluation
plan before operand checking. The operand checker therefore does not add a
same-block/cross-placement whitelist to the already proved order/availability.
The actual property result, consumer, base/receiver identity and storage
obligations remain binding; this does not license callee rereads or `.call`.

## Complexity and remaining scope

Candidate, interval and verifier passes are O(operations + uses + blocks); the
nested assignment availability index has the logarithmic bound above. They use
O(operations + uses + blocks) bounded scratch. Existing budget admission accounts for
their arrays/work. No per-value graph traversal or selection-count limit is
introduced. Tests exercise 0/1/200/201/402 transparent copy dimensions, register
permutations and three explicit historical profiles.

Current event proofs remain local normal-flow proofs. A split between a producer
and its first use retains the original standalone snapshot; it is not a VM
restriction and does not reject that otherwise supported source. Phased
use-site assignments still need the common commit/throw/catch version model.
Literal initialization and protocol projections retain their own obligations.
Do not expand these boundaries with opcode/graph-shape exception lists.

The source oracle independently compares decoded generated functions with
handwritten JS for eager writes, typeof, computed reads, equality, one/repeated
call arguments and computed-write refusal cases. It observes Proxy/getter/key
conversion events, original receiver, shared-value identity, mutation and
injected throws. These are generated-source behavior checks on Node, not pinned
Ark VM execution or whole-record semantic/style acceptance.

## Selection route exits (Round 46)

See [selection-consumers.md](selection-consumers.md) for typed exit evidence,
materialization boundaries, independent route verification and the deferred
joint predicate/keep-edge projection. A materialized selected value remains one
stored result; later reads do not replay either arm or merge independent getters.

## Snapshot candidate commit boundary (Round 59)

The indexed-value cases in o8/10284 m12516 and o28/10155 m11832 have the same
located failure: producer op24/PC59, Use34, consumer op33/PC82. Construction sees
that consumer as Root; logical-left discovery changes it to LogicalLeft. The
final candidate check then rejects the consumer placement. This is local plan
consistency, not an additional iteration/catch/source-language premise.

Candidates now retain a fixed-size typed reason and the considered occurrence
and producer/consumer placement. Missing shape, non-expression/non-eager input,
reference/snapshot role, predicate duplication, consumer placement and the
occurrence filters remain distinct. Evidence travels through EvaluationFailure,
both record JSON paths, receipts and abc_semantic. No existing error enum or
resource class changes. A non-result operand has no candidate producer identity.

Snapshot selection remains provisional until logical-left discovery finishes.
`CommitPredicateSnapshots` uses the same candidate proof as the final verifier,
before logical routes consume the forest. A newly ineligible snapshot restores
its original materialized definition; the existing bounded dependency walk
also retains affected saving assignments in its input tree. There is no catch
of verifier failure, whole-method retry, new consumer admission, or change to
control, declarations, names or catch staging. Valid candidates stay unchanged.
Logical-left ownership is settled here: logical domain composition only selects
new edges from Root producers and does not convert an owned LogicalLeft back
to Inline. The final verifier still independently checks candidates, first
observation, event intervals and exactly-once consumption.

The additional pass is O(operations + uses + blocks), with precharged linear
scratch; it allocates nothing beyond a scan when there are no snapshots.
Unit tests cover copy/register/split-block variants, invalid/duplicate/missing
consumption, JSON round trips, and 200/201/400/800 with exact commit scratch and
work boundaries. The real es2abc fixture and its Node oracle are documented in
`tests/integration/fixtures/snapshot_candidates/README.md`.

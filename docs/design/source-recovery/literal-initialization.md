# Literal Initialization

## Late Phi inputs

A property value merged after allocation has no producing operation that can
be nested at the allocation. For each direct input, resolve its existing SSA
alias and ask the shared dominance view about availability at allocation.
If a Phi is unavailable there, request statement placement for the object
or array. Propagate through enclosing owners with the existing staging pass.
The fresh plan must still validate ownership, commits, observations and
exception order. Independent verification rejects an expression plan that
reads the same Phi too early. Exercise both forwarded and copied inputs,
including cases where the merge dominates allocation.

## Nested literal layout and grammar

Rule 144 prints a literal over multiple lines when one of its own values is a
nonempty object/array literal. Scalar fields and empty literals remain compact.
This is presentation of the existing typed AST, not a recovery admission rule:
it neither selects source ownership nor changes allocations, references, effect
order, exception scope or inferred function names.

Object/array elements carry an explicit AssignmentExpression grammar context.
An object literal can start in these positions without the leading-brace
ambiguity of an ExpressionStatement. The common printer therefore omits its
extra object grouping there; other expression destinations retain their existing
grouping. Computed `__proto__` definitions and operator grouping remain unchanged.
Provenance: ECMA-262 Object Initializer, Array Initializer and Expression Statement
grammar; implementation uses the existing printer and introduces no dependency.

Each emitted aggregate scans its owned properties once to choose layout, then
the existing iterative action stack emits them. Owned actions retain their tree,
depth and original expression/property spans. For P emitted properties and L
output bytes, the additional work is O(P+L); the layout flag and grammar context
add constant-sized action state, without a copied subtree, recursive host stack
or width-measuring pass. Indentation contributes actual output bytes, so deeply
nested output may grow faster than depth; it is still charged to the existing
output/work budget and fails with typed limits rather than dropping semantics.

Decoded nested-literal fixtures compare getters, Proxy receivers, object
identity, exceptions and original spans across three profiles. Existing buffer
fixtures exercise 200/201/402 properties, nested arrays, `__proto__`, repeated
allocation and overwritten definitions. Two actual whole-record oracles now
execute the ROUTES and CommonConstants ESM and a live importing consumer, after
ABC-only generation finishes. They compare complete descriptor/identity graphs,
hostile prototypes, fresh module activation, repeated evaluation, mutations and
empty-class constructor/new.target behavior. Source const/readonly/types are
not inferred by this printer change, nor does it complete other record gates.

## Original-site phased selection bindings

Rule 126 keeps an unfused closed selection as one assignment to its original
phi binding. Multiple observations read that binding; they do not replay the
predicate, getters or chosen arm. Eager operand fusion retains its own unique
input and final execution/catch proof. It is no longer the only representation
of a nested family.

Original-site candidates reuse the inline-root, predicate-prefix, effect-order,
leaf-identity and external-observation analyses. Root predicate snapshots stay
at their original position. A child prefix remains inside its actual selected
arm. The common source-control adapter binds every branch, arm, edge and join
before granting any prefix ownership; bottom-up closure and a parent pass
remove incomplete families. Failure therefore retains the original statements.
No provisional prefix ownership is published in EvaluationPlan. Tree building
and fresh flow verification independently reconstruct the same source regions.
Their existing ExpressionScopes analysis checks each ordered phi/prefix
expression against its original protected/handler scope. Original-site prefixes
with pre-throw copies still need a staged-expression representation.

Phi expression input indexing now consumes verified flat aliases. Original
transport observations are excluded while the real phi UseId is retained;
primitive strings use the same producer/availability/must-reach proof as other
expressions. No PC/register pattern or constant producer list defines recovery.
The common assignment, conditional and sequence AST and printer are reused.

Independent decoded fixtures cover multi-observation strings, aliases, split
blocks, 200/201/geometric nesting, mutable getter results and original exceptions.
The paired pasteboard test generates ABC-only source first, then separately
loads the reference to check updateBreakpoint behavior and conditional style.
Its record and constructor remain incomplete. Remaining general phi bundles,
shared reconvergent tails and unsupported control representations are separate
gaps; this capability does not complete phase one.

## Nested phased control arms share their original phi

Rule 125 indexes normal CFG paths in iterative successor-first order, retaining
all exceptional edges in the original graph. Original phi input edges seed
leaves; a branch closes compatible child paths into the existing SelectionChild
and SelectionRegion representations. Every original leaf edge and child has
one expression parent. Disjoint leaf counts therefore measure actual coverage,
not only matching cardinalities. Partial children keep the same merged phi;
only a complete enclosing family may own its actual eager consumer.

Predicate dependencies use the same inline/module root forest and root-use
prefix analysis as operand checking. Roots resolve through typed parent edges,
independently of operation storage order. The operand checker checks every
child's prefix, leaf identity, execution count and original catch/staging scope
before granting ownership to the enclosing group or its dependent expressions.
A control child has a typed parent and no invented eager input or intermediate
phi. The fresh checker reconstructs the records and child map.

Control binding retains the actual branch/header, selected arms and original
join. Tree construction obtains child decisions from the existing control
adapter: a phased Commit has no operation range and cannot supply a physical
last-operation predicate. Scalar identity predicates may combine origins on
their checked condition node; independent correspondence still validates all
origin membership. The same FunctionTree, ObjectExpr and printer emit nested
conditions and whole objects without an alternate writer.

This path currently composes closed acyclic expression families using existing
single-expression phi edge bundles and the existing operation-result predicate
representation. Direct entry/literal predicates need a representation extension;
this is not a language restriction. General phi materialization outside closed families,
shared reconvergent expression tails, general staged arrays and legacy
member-prefix/joint-suffix corridors retain representation gaps. No block
identity, register/PC layout, opcode sequence or fixed nesting count supplies
production semantics. A foreign effect or changed catch scope retains original
statements; it does not disappear to improve output style.

## Nested phased operands retain their final execution scope

Rule 124 separates a selection's actual syntax consumer from its execution
owner. A pure comparison may consume an inner selected value while its result
feeds an outer decision. The comparison has no exceptional dispatch and cannot
stand in for the original throwing consumer's scope.

Candidate selections are grouped by actual eager consumer and operand order.
The existing inline source roots connect each group to its enclosing candidate
selection. A bounded queue checks enclosing groups before their dependencies;
only a successfully checked parent supplies an execution owner. Cycles and
failed parents remain at their original placements. An ordinary inline subtree
uses its already checked source root. Syntax input, transport, merged phi and
original branch identities remain separate from this execution field.

Selected throwing arms and ordered predicate prefixes compare their original
catch/staging signature with that final owner. Existing def-use, conditional
arm, operand-order, Reference and inert-interval obligations remain binding.
The fresh verifier independently rebuilds groups and execution owners, including
rejection of a corrupted execution field. There is no optional-chain template,
opcode sequence, register/PC layout, producer list or selection-count admission.
The existing forest, object initializer and printer compose native conditional,
optional-member and object expressions without a new AST or writer.

For S candidate selections, grouping/sorting costs O(S log S); the dependency
queue adds O(S) work and O(O+S) storage for O operations, plus the existing
selection/corridor and catch-signature checks. Each group and dependency is
visited once. This does not remove legacy discovery, member-prefix or final
suffix corridor limits, and does not claim general nested-arm/array recovery.

## Phased predicates own their execution prefixes

Rule 123 indexes root-use equations for phased condition dependencies. A
reverse-use Kahn worklist resolves each source root only after all external
consumers have resolved to one terminal owner. Multiple uses inside that owner
are allowed; competing owners, unresolved cycles, phi-edge observations and
callee acquisitions do not acquire predicate-prefix ownership. Existing inline
subtrees and module pairs retain their previously checked roots and References.

Pure execution anchors expose each candidate prefix and its decision to the
same EffectOrder equations. Exact predecessor and must-reach successor
identities prove one complete ordered prefix on every normal path. Original
full-flow successful-Commit dominance proves each result available at the
decision; throwing roots retain the final consumer's original catch signature.
Anchors never claim a language effect or substitute for those obligations.
No single-entry corridor, same-block, adjacency, operation sequence or producer
list is required for this prefix proof. Independent operand checking recomputes
the index and prefix, while the existing forest emits the prefix within the
conditional expression and the existing object analysis composes the initializer.
Necessary snapshots preserve a raw VM predicate that tests a value more than
once without replaying its getter.
This placement represents ordered predicate evaluation and its pure dependencies.
Pure-only materializing snapshots keep their original placement; moving those
into assignment sequences adds syntax without composing an ordered evaluation.
Their eventual binding elimination remains a separate recovery gap.

The root-use worklist is O(O+U) work/storage. Grouped prefix sorting costs
O(P log P), followed by O(P+U) checking across disjoint root/use lists, plus the
existing EffectOrder/dominance costs. Every edge is indexed/processed once;
there is no per-condition CFG walk or fixed-point retry. Scratch and retained
capacity use the existing invocation budget; no dependency or proof/publication
wrapper is introduced.

Decoded three-profile regressions cover register aliases, copies and block
subdivision at 1/200/201/402 sizes. A foreign debugger event, an early return
after the getter and a potentially nonterminating pure loop refuse movement.
Cleared prefix ownership is rejected independently. Native object output is
executed against a separate instruction-semantics oracle over 769 combinations
of changed getter results and first/second-read failures, preserving raw
predicate behavior, original thrown identity, read count/order, fresh identity
and own descriptors.

Rule 123 alone did not compose nested selected values inside predicates.
Rule 124 adds the execution dependency described above; its actual paired VoIP
output now composes the optional scene and enum selection into the native object. The member-Reference prefix and joint-selection suffix
paths retain their documented legacy corridor limits. These are implementation
gaps, not language rules, and no new local patterns extend them here.

## Phased object initialization composes checked source operands

Rule 122 reuses `logical_objects` and the common ObjectExpr forest for staged
objects whose RHS expressions have already acquired valid phase-expression or
selection ownership. LiteralPlan remains independently checked: allocation
identity, complete own-definition coverage and absence of early observation
are prerequisites. The allocation retains its original root and snapshot.

An iterative functional-forest walk resolves operation parents, selected phi
arms, checked module guard/read pairs and existing native nested initializers.
It rejects cycles and resolves each parent once. EffectOrder projects those
already owned operations into their source consumer event; exact predecessor
and must-reach successor identities then prove the complete definition chain
on every normal path. Projection alone cannot authorize folding: original
expression execution count, leaf identities and catch signatures are still
checked by their common owners. No block identity, adjacency, producer list,
selection count or serialization order is an additional admission condition.

One canonical use census checks each external source leaf at the original
allocation using full-flow dominance. A pure late snapshot remains late unless
its expression has actual source ownership; language membership alone does
not move a binding. Ordered throwing operands retain the original catch
signature, including catch copies. A nonthrowing allocation with later catch
staging still has the existing representation gap. Promoted definitions use
the common initializer placement; fresh verification reconstructs pre-fusion
statement consumers before checking RHS scheduling and recomputes the object
candidate independently. TreeFlow and operand checks consume the existing AST.

The ownership walk and census add O(O+U) work/storage, plus the existing shared
EffectOrder and catch-signature analysis costs. Actual capacities and work are
charged to the same invocation budget. There is no per-object CFG walk, new
dependency, private final IR or proof/publication wrapper.

Three-profile decoded fixtures compose conditional, getter, member-call and
TYPEOF operands, including 1/2/200/201/402 copies/definitions and register
aliases. Barriers, early observation and an unowned late snapshot remain
negative; forged final-definition ownership and missing object ownership fail
fresh verification. Independent JS executes 83 repeated member-call cases,
checking separately read callees, receivers, prior effects, original thrown
tokens, fresh identity and own descriptors. Computed `__proto__` keys retain
data-property semantics.

Unowned effectful predicate prefixes, general staged arrays and remaining
legacy nested/corridor paths are still implementation gaps. In particular,
the actual VoIP object's optional scene read still occurs as a separate prefix.
The fixed five ABCs have unchanged source bytes in both contracts; this general
capability does not close their remaining semantic or source-style acceptance.

## Phased initialization uses the shared all-path effect order

Rule 121 extends the existing EffectOrder to phased SSA. Its predecessor and
must-reach equations follow normal edges; original full-flow dominators prove
availability after the operation's successful Commit. Catch entries start
separate effect histories, even if a normal backedge reaches an entry. A typed
ValueReturn ends normal source execution despite its synthetic valueless Commit.
Neither a normal-only dominator tree nor a serialization position proves
availability on an exceptional path.

LiteralPath now uses this analysis for both ordinary and phased objects and
arrays. If every RHS is a language value already available at allocation,
exact predecessor identity and the next must-reach effect prove the definition
chain through pure splits, joins, copies and block subdivision. Once that proof
succeeds, no same-block, fallthrough corridor or adjacency condition is added.
The original def-use census still rejects an observation before completion,
including a catch copy of a partially initialized object. Catch signatures and
expression ownership remain separate obligations of the existing phased path.

Three-profile decoded regressions build complete exception trees and native
object/array expressions with 1/2/200/201/402 copies and definitions. Bypass,
getter barriers, potentially nonterminating pure loops and catch observations
do not acquire this capability. Independent JS checks preserve fresh identity,
prototype, input identity and own descriptors, including the computed
`["__proto__"]` key. Array numeric keys are resolved by the normal constant
boundary, rather than changing the expression forest's representation.

The existing iterative Kosaraju and sparse must-reach solver are reused; the
extension adds O(B+E+O) work/storage beyond the existing availability analysis,
with vector capacity charged to its original budget. There is no new dependency,
per-definition CFG walk, sample dispatch or proof/publication wrapper.

Late or conditional RHS expressions still use the old owned-expression path.
Its remaining corridor/nesting restrictions are implementation gaps; this
extension does not complete phased staged-to-native conditional objects.
The common printer can still retain an empty pure branch outside the literal.
That representation gap is not evidence of complete source-style acceptance.

## Phased conditional operands share control ownership

Rule 120 replaces the member-argument-only selection record with
PhaseSelectionOperand. Its typed owner distinguishes a direct eager consumer
from the original member Reference; both use the same selection, canonical
use census, arm ownership, transport and fresh verification. DescribeEvaluation
owns input order, repeated-input and reference/key conversion obligations.
Direct consumers do not invent a callee or bypass those obligations.

The current placement proof covers an original join-to-consumer interval
with no observable event or edge/catch copy. More general ordered sibling
operand composition remains an implementation gap, not a language invariant.
The existing normal-interval index proves this by comparing
effect positions in O(1), rather than repeating a graph walk for each selected
value. Throwing arms retain matching original catch signatures. Shared values
keep snapshots; a getter between the selection and field definition also
keeps the selected value at its original position before that getter.

The common ConditionalExpr/LogicalExpr forest and tree verifier consume the
same records. Sorting and lookup use actual consumer OpId and input UseId;
member callee/receiver and enclosing Reference proofs remain distinct. This
restores conditional field RHSs in the actual VoIP record, with independent
style and paired behavior checks. Three-profile decoded fixtures also
compose the same conditional with a TYPEOF operand, proving that the consumer
capability is shared with scalar expressions rather than field-only lowering.
It does not complete reconstruction of an
entire staged object as a native object literal.

Storage remains O(B+E+V+U+I+S+P+A), where S is selections, P owned prefixes
and A ancestor references. The existing census/index is linear, selection
sorting O(S log S), and lookup O(log S); retained vector capacities remain
charged to the existing evaluation/tree budgets. No new dependency, per-value
CFG traversal, sample dispatch or publication/proof wrapper is introduced.

## Staged statement operands use common expression scheduling

Rule 119 distinguishes allocation-owned native literal RHSs from staged
definitions that remain statement roots. Only native RHSs retain the literal
pin; staged RHSs use the existing local or phased operand scheduler. Independent
evaluation verification reconstructs the same ownership distinction before
checking all proposed edges. This is not permission to reorder the staged
object's allocation or definitions.

Phased consumers use DescribeEvaluation's eager input and source-lowering
capabilities rather than requiring a result-producing parent. Stored-value
reference boundaries, predicate snapshots, exclusive canonical uses, ordered
effect suffixes and actual catch-copy signatures remain binding. A resultless
consumer is the final execution owner; an effect subtree with no matching catch
evidence retains its snapshot immediately, preventing a failed outer fusion
from disturbing already valid inner Reference ownership.

Decoded three-profile tests combine a selected initializer with a later getter
RHS at 1/2/200/201/402 copies. The later getter becomes the field RHS directly;
debugger barriers and repeated consumers retain snapshots. Complete exception
trees and independent verification check original exceptions and ownership.
The Node oracle separately checks getter count/order, original thrown tokens,
fresh object identity and own __proto__ descriptors. This is operand fusion,
not completion of phased staged-to-native object reconstruction. The existing
producer capability and corridor limits remain implementation gaps.

No additional graph index or retained storage is introduced. Capability checks
are O(1) per existing operation/edge; the shared linear scheduling, retry and
catch-copy accounting retain their previous complexity and budgets.

## Selected object initialization through common identity and prefixes

Rule 118 removes `allocation.block == first_selection.header` from ordinary
selected-object recovery. The existing logical Domain already includes the
checked linear execution prefix and independently rebuilds its effect intervals.
That proof retains allocation execution count, ordered definitions, exclusive
consumption, intervening effects and exception constraints; a block identity
condition adds no semantic evidence after those obligations are discharged.

Object consumers are indexed once by the existing EvaluationAliases roots.
Checked copy/identity-phi transports are equations rather than observations;
all eventual users, including additional escaped uses, participate in the
canonical census. Domain dependencies and the forest's staged receiver lookup
resolve through the same roots. Original instruction operands and source anchors
remain intact. This introduces O(U+V) scratch and O(U+V) census work, charged
to TreeCheckBudget, with no per-allocation alias or CFG traversal. Fresh
evaluation verification recomputes the census and interval equations.

Three-profile decoded bytecode cases insert 1/2/200/201/402 pure copy/block
prefixes between object allocations and selected initializers. Complete trees
and instruction sources are checked; independent Node execution adds a split
layout to the existing nested/sibling scenarios (5,600 total). The same prefixes
with an intervening debugger effect or a second object consumer still refuse
fusion. Existing forged ownership and consumer cases remain negative.

This change does not close phased staged-to-native reconstruction, non-linear
prefix ownership, or the remaining physical-order/field-join candidate limits
in ObjectRoute. These are implementation gaps, not language requirements, and
must be replaced through the common analyses rather than extended with shapes.

## Available-value initialization across ordinary control flow

Rule 116 removes the normal same-block restriction when every RHS is already
available at the actual object/array allocation. LiteralPath builds the existing
EvaluationAliases and EffectOrder once, charged to the literal budget. Exact
copy/identity-phi transport retains the allocation identity. Forward must-reach
effect successors and exact predecessor identities establish one ordered own
definition chain per allocation on every path; write counts only bound the walk.
Dominance and ValueAvailableAt prove RHS availability, independently of physical
instruction/block order. A bypass, repeated write, intervening observable effect
or pure nonterminating path cannot acquire that native capability.

The normal and phased routes share one indexed canonical-use census. Pure alias
operands and identity-phi equations transport the same object; actual observations
must follow its last definition, including normal phi-edge uses. Exceptional
snapshots of an unfinished object still refuse. Native normal field ordering uses
the common reverse-postorder position, not OpId sorting. Existing nesting,
own-property descriptors, dense array indices, value-domain and origin checks
remain binding. No source names, opcode sequences or fixed selection counts
define this capability.

Late owned expression trees retain the existing local normal interval; phased
initialization retains its checked unique corridor and catch-copy obligations.
Conditional/late RHS composition and staged-to-native reconstruction remain
representation gaps. This rule does not widen those paths by adding more shapes.
The Rule 81 description below records the earlier availability change; its normal
local-interval restriction now applies only where the shared capability above
has not discharged the available-value initialization obligations.

Provenance is the existing common copy/phi SCC, dominance and bidirectional
effect-order implementations; no dependency or licensing change. Additional
owner/capability construction and the use census are O(I+U) time and O(I+V)
scratch, plus the existing alias/effect analyses and O(P log P) field sorting.
Every owned write participates in at most one allocation-chain walk, with at
most one failing edge per allocation. There is no per-object CFG traversal.
Independent verification recomputes these common facts. Budget/work checks do
not establish whole-process RSS compliance.

Three-profile actual bytecode fixtures generate 60 complete functions spanning
contiguous, split, diamond and reverse physical layouts at 1/2/200/201/402 fields,
with repeated register copies and decisions. Common instruction/tree validation
and 720 independent Node scenarios check fresh identity, exact property order,
descriptors, prototypes and inherited setter/coercion avoidance. Fifteen decoded
bypass/repeat/pure-cycle/read/barrier negative fixtures refuse. Synthetic IR
ordering checks separately cover 1/200/201/402 fields and definition-order
tampering; they are not reported as raw ABC source receipts. The fixed-five
export has no new complete records or changed source bytes for this component.

## Allocation-site availability instead of phi block identity

Rule 81 removes the phased `phi.block == allocation.block` admission in
`EarlyValue`. Literal planning retains the dominator result already computed by
fresh `VerifyValueFlow`/`VerifyPhasedValueFlow` and calls the shared
`ValueAvailableAt` query at the actual allocation. Entry, operation result,
successful Commit, phi entry and catch entry use the same availability semantics
as the original operand verifier. A different block alone is neither permission
nor a refusal. The retained dominator vector is charged to the literal budget;
this adds O(B) retained storage and O(1) work per early operand, without another
dominator build or a per-property graph walk. The existing Lengauer-Tarjan
implementation and its provenance remain unchanged.

Availability is only one obligation. Native initialization still has its checked
ordered interval/unique normal phase corridor, actual SSA identity, no unfinished
observation and catch-copy obligations. That interval cannot reenter a phi block
dominating its allocation, so its edge copies cannot change that phi location
between allocation and definition. The normal route keeps the same local native
interval. Late phi values and pre-Commit operation results cannot become early
leaves. Production aliasing still retains the first materialization of mutable
phi/catch storage; this change does not relax that separate contract.

Three-profile encoded cases cover a selection before allocation with copies and
block splits at 0/1/200/201/402, and a selection after allocation as a negative.
Additional candidate-IR cases legally forward pure copies to the same phi and
verify literal/evaluation plans independently; the old block admission rejects
that representation. Original encoded cases also build and independently check
exception source trees and compare native behavior, including fresh identity,
own `__proto__` descriptors, inherited prototype behavior and no coercion/getter
effects. The forwarded candidate is **not** a raw imported-ABC source receipt:
`VerifyImportedPhases` still requires original import correspondence. Extending
that correspondence to proved working-IR edits remains open; no copy-pattern
exception or new publication premise was added here.

The separate first-own-definition gap across a selection remains open. Existing
staged assignment requires a buffered writable own property; replacing a first
own definition on an empty object with ordinary assignment could invoke an
inherited setter. This rule neither permits that substitution nor completes
stage-one acceptance.

## Native binary initializers

ValueBinary with two operands and an independently established Language result
can use the existing native BinaryExpr inside normal or phased literal ownership.
This changes expression eligibility only: arbitrary arithmetic is not promoted
to Language, and VM NaN/internal-value refusals remain input-proof failures.
Original operand order, conversions, single-use ownership, initializer intervals
and phased catch snapshots remain checked. Shared results and debugger barriers
refuse instead of duplicating or moving evaluation. The eligibility check is O(1),
with existing reverse operand ownership and independent canonical-use scans;
there is no new dependency, per-expression graph walk or physical-memory claim.
Decoded tests and independent native JS oracles cover string addition, strict
equality, relational comparison and bitwise OR, including coercion and throws.

## Initialized cell guards on phased paths

The common completed-store/conditional incoming-cell proof also identifies
nonthrowing hole guards before phased literal planning. Literal verification
rechecks CellEvaluation before excluding such guard operands from the canonical
use census and guard operations from initializer effect intervals. Placement
alone is insufficient: missing, stale or invalid initialization evidence refuses.
Original phase edges and PC origins remain available to independent tree checks;
conditional incoming evidence still requires enclosing family discharge.

Guard lookup is O(1) per operation/use after the existing indexed initialization
verification; the extra pass is O(I+U), plus one existing cell-verification cost
per literal validation. No per-guard dominator rebuild or alias walk is added.
Three-profile decoded tests cover 1/2/200/201/402 nested fields, checked exception
trees, forged witnesses and native source payload/identity behavior. This does
not establish full ProgressBar acceptance or process RSS compliance.

## Unobserved phased transport inside native literals

Phased use censuses exclude operands of an independently checked pure dead
subgraph, as well as verified aliases. `VerifyElidedPureEvaluations` checks every
proposed elision for pure effects and no exceptional completion, then checks all
uses for closure: a dead result cannot reach a retained consumer or phi/catch
copy. It is independent of the builder's backwards liveness worklist. The extra
verification costs O(operations + uses) time and O(1) scratch memory, charged to
the existing literal budget. No original graph operation or PC is removed.

Nonthrowing ordered allocations retain their creation/identity and operand
interval checks, but have no exceptional exit for catch comparison. Throwing
owned effects still require the enclosing allocation's handler and staged-copy
sources. Shared results, unfinished observations and changed catch snapshots
remain refusals; a forged dead label cannot hide either an effect or a retained
copy result.

Three-profile decoded fixtures cover pure copy chains and nested empty arrays
at 2/200/201/400/800 copies/properties. Serialized nested read/array functions
traverse common file/family emission, ABI, instruction sources and the printer;
elided copy PCs retain anchors. Independent complete-function behavior checks
cover getter/Proxy effects and thrown identity, fresh outer/inner objects and
arrays, prototypes and descriptors. Actual PageA 7421 now passes literal and
phased evaluation planning; its common expression/call reference construction
remains incomplete. Focused evidence is not whole-record paired acceptance.

## Native unary initializer expressions

Common literal nesting admits the shared single-input lowerings for negate,
bitwise not, logical not, typeof, ToNumber and ToBoolean. This changes expression
ownership, not numeric-domain admission: the existing input and tree proofs must
still certify a language value, including the VM NaN representation restrictions.
ToNumeric and increment/decrement now reuse the common numeric-domain and
exclusive UpdateBinding lowerings. Updates save their operand once to compiler
scratch and perform native prefix update there; they do not write the source
operand or substitute arithmetic by one. ToNumeric uses identity for proved
non-NaN Number input; other Language inputs return the old value of an exclusive
postfix scratch update under the resource-exclusion contract. The common
operand and flow verifiers check that contract and scratch ownership. Literal
eligibility does not bypass those checks or certify subsequent arithmetic. VM
predicates that repeat a snapshot operand remain outside this admission.

Primitive ValueCopy loads are admitted only for a typed integer, float or special
constant input with no effects or exceptional completion. ValueId copies are not
primitive leaves. Original constant/unary sites stay in the shared origin DAG.
The same unique-use census, laminar operand/property order and actual catch-copy
equivalence apply on both normal and phased paths; sharing cannot duplicate
coercion or creation. No new writer, dependency or per-variable graph walk is added.

Decoded fixtures cover all six admitted forms in three profiles, 2/200/201/400/800
unary properties, shared-result refusal, uncertified general-language NEG and
unsupported numeric updates. Serialized constant NEG and dynamic bitwise-not
fixtures traverse common file/family emission, ABI, instruction sources and
printer positions. Complete generated functions are compared with independent
native expressions for getter/Proxy/ToPrimitive order, arbitrary thrown identity,
BigInt/Symbol and numeric cases, effects, fresh objects and own descriptors.
These focused checks do not constitute full-record paired acceptance.

## Phased native initializer nesting

The same literal ownership model now admits fresh aggregate, read and call
subtrees on unique normal phase corridors. Canonical operands use the independently
checked evaluation alias map; one census over all uses rejects shared results,
unfinished aggregate observations and catch/phi snapshots through those aliases.
A supplied nesting witness is checked rather than reconstructed by the verifier.

The laminar stack retains original allocation, operand and property order. Each
folded effect and definition must have the outer allocation's exception target
and identical staged catch-copy sources. Reusing `PhaseCorridors::SameCatch`
checks actual throw bundles, not just lexical try membership. Different handler
ranges and a changed catch-visible local remain refusals. Environment/state
barriers and arbitrary late snapshots are not erased. No original SSA/phase
operation, edge, scope or PC is edited.

ExpressionForest's existing bounded dependency worklist resolves initializer
bases through those aliases. The shared origin checker likewise recognizes the
actual nested RHS, keeping separate allocation/read expressions and definition
properties. Native member references across phases use this freshly checked
nesting placement; independent CallPlan and operand checks retain the exact
receiver. No `.call`/`.apply` adapter, new writer or dependency is introduced.

Beyond existing flow verification and definition sorting, the added census and
corridor indexes cost O(operations + uses + blocks + edges + original copies)
time and space. Each compared catch bundle is charged to its own original site;
there is no per-property graph walk or nested ancestor scan. Retained plan-byte
accounting is not peak-process RSS evidence.

Actual decoded fixtures for profiles 12.0.2/12.0.6/13.0.1 exercise nested own
initializers through shared evaluation, exception AST, TreeFlow and semantic
checks at 1/2/200/201/400/800 properties. Missing/wrong consumers, reordered
properties, shared aggregates, unfinished catch observations and unequal
exception/catch snapshots refuse. Serialized file fixtures also traverse class
and family emission, callable ABI, instruction sources and the common printer.
Independent JS references cover getter/Proxy order, native receiver, arbitrary
throw identity, retained effects, fresh outer/inner objects, own descriptors,
inherited setters and exact original printer positions. These are focused
functional checks; full-record paired semantic/style acceptance remains open.

The historical normal-path extensions below describe their original delivery
scope. This section extends their shared ownership checks to phased nesting;
late arithmetic and guarded module RHSs are not added by this change.

## Immediate operands shared by literal initializers

Multiple source reads of an original immediate copy may use separate literal
leaves. The copy must read an exact language primitive operand without an
allocation, context read, throw or other effect. The planner detects competing
initializer uses and observations outside the aggregate in one canonical use
census. The shared scheduling query treats these source operands as literals,
and the original copy remains a checked elision anchor. Operand verification
rechecks the original primitive and its exact value at each use, including
floating-point bits. The raw SSA and phases retain their original identities.

Effectful values and values with reference identity retain single evaluation
and the existing storage or nesting requirements. This projection covers raw
immediate copies. Other forms of repeatable value require their own equality
proof. The additional census is O(uses) with an OpId-indexed mask allocated only
when a shared immediate is found. There is no per-consumer flow analysis.

## Late construction expressions

Normal block-local initializer nesting also admits `ValueConstruct`, using the
same typed operation and common call/expression checks as a standalone `new`.
The constructor result must have one initializer consumer; its callee and
arguments retain their exact operand order and effects. The independent use
census rejects an unfinished enclosing object passed into construction and a
construction result shared outside the initializer. Exceptions, replacement
objects, getter receivers and allocation identity are not erased. Phased
initializer admission is unchanged.

`literal_construct_test` decodes actual create/new/read/own-store bytecode and
checks evaluation, tree flow and printing at 1/2/200/201/400/800 properties.
Its malformed nesting proof is independently refused; structurally valid
escape/shared-result graphs are refused. `literal_construct_source_test`
compares complete generated functions with an independent object initializer
through 28 constructor/getter/Proxy effect and throw scenarios, object identity
and property descriptors, plus six non-constructible values. This is focused
source behavior evidence, not full-record or paired-corpus acceptance.

## Aggregate operands of late expressions

Normal block-local expression operands may now be nested fresh objects or arrays,
including primitive literal buffers and owned initialization writes. The same
unique-consumer census forbids sharing or escape. The laminar stack checks their
enclosing literal owner through the expression consumer, rather than requiring
an immediate own-write consumer. An operand's interval ends at its final owned
definition, or allocation for a buffer/empty leaf; it must finish before the
consumer and before the next operand begins. Property intervals still preserve
their original effects. Arbitrary late values and phased nesting remain outside
this extension.

ExpressionForest constructs mixed read/call and aggregate/property dependencies
with a bounded Kahn worklist. Each checked nested node has one syntax parent;
initializer consumers point to the actual allocation. Pending child counts and
one parent edge per node give O(O+N) additional time and O(O) storage for O
operations and N nested nodes. This orders AST construction, while LiteralPlan,
TreeFlow and operand checks preserve runtime order. Cycles or unresolved nodes
are typed failures. No recursive lowering, repeated scans, third-party code or
new dependencies are added; buffer-property assembly keeps its existing cost.

The decoded constructor fixture now includes `{value: arg.value}`, `[9]` and
`{}` as three arguments at 1/2/200/201/400/800 properties. Reordered arguments
and shared aggregate results refuse, including a forged LiteralPlan whose
consumer edges match the reordered graph. An additional unit fixture alternates
aggregate/property and constructor edges at 1/2/200/201/400/800 nesting depth.
The complete generated argument function passes 288 independent JS cases for
effect/throw order, replacement objects, Proxy construction, exact argument
identity, retained mutations, prototypes and descriptors, plus six checks that
arguments evaluate before a non-constructible callee throws TypeError.

Real PageA 7255 now reaches a complete tree, TreeFlow, ABI and instruction-source
checks. The enclosing family still fails in later child 7366; this remains
component evidence, not complete record publication or paired-source acceptance.

This implements the first proof component of T07, not permission to replace an
arbitrary own-definition with assignment. The working IR must already have
input/effect correspondence; fresh normal-flow verification additionally checks
use-chain integrity and operand availability for every planning/check invocation.

## Initial Domain

LiteralPlan groups all live ValueOwnWrite operations by their exact allocation
OpId. The receiver must be the direct result of a live empty ordinary object
allocation, in the same basic block, earlier than every grouped definition.
Copies/phis are not guessed to be aliases: existing proved copy rewriting may
resolve them before this pass; unresolved aliases are explicit refusals.

Every definition retains the original operation, key and RHS occurrence. No
deduplication by pool index or property spelling occurs. Duplicate names must
keep definition order. Both admitted own-store and DefineField operations on
these fresh ordinary objects produce writable/enumerable/configurable data
properties. Pinned v7 provenance: RuntimeStOwnByName and RuntimeDefineField in
`ecmascript/stubs/runtime_stubs-inl.h`; own-store's class non-enumerability branch
does not apply to a freshly allocated ordinary object. No upstream source is
copied or new runtime dependency added.

All RHS values must already be available at allocation: literals, language
entry/phi values, or dominating operation results. A same-block result produced
after allocation refuses with kLateValue. A language-domain check does not
itself make an ABI entry printable; subsequent binding/ABI checks still apply.
Allocation uses other than the group's exact receiver occurrences must follow
the last definition. This includes copies, property reads, calls, writes and
using the object as a stored value. Cross-block uses and phi incoming uses occur
after the allocation block under fresh flow proof; same-block definitions cannot
be bypassed by a normal branch. Exceptional handlers are not introduced by this
normal-flow plan. OOM differences remain excluded only by the established source
contract, not by changing decompiler memory limits.

## Independent Check and Cost

Planning collects D definitions, sorts (allocation, definition) once, and forms
flat contiguous ranges. Verification checks supplied ranges, unique allocations,
increasing definition order, exact receivers, RHS availability and complete
one-time coverage of all live own-definitions. It then follows each allocation
value's use chain once to reject early observation. It does not regenerate or
compare against a new candidate plan. Distinct checked allocations have disjoint
result-use lists; no per-object graph scan, ancestor walk or transitive alias
closure is performed.

Beyond the shared normal-flow checker, planning costs O(O+U+D log D), checking
O(O+U+D), and additional storage O(O+D), for O operations and U uses. All scans,
sort comparisons and capacities share the invocation's remaining work/byte
grant; checker invocation does not reset the allowance. Reported retained bytes
are not whole-process peak RSS. Tests for 200/201/geometric growth and exact work
limits are written but uncompiled/unrun during the testing pause.

## Source Integration

Source rules 18 connect this proof to evaluation, the owned AST and printing:

1. A typed property arena and object expression use computed string keys
   for data definitions, including `__proto__`; never colon-style prototype
   setters, ambient Object.defineProperty, or normal [[Set]] as a substitute.
2. Evaluation pins RHS snapshots that dominate allocation. Do not inline/move a getter,
   call, closure creation, or function-name inference into a property initializer
   merely because the property's raw ValueId is available.
3. Evaluation/effect verification uses an explicit initializer placement and
   freshly verifies the supplied LiteralPlan before relocating definitions.
4. Independent TreeFlow/operand checks verify actual property order, keys,
   RHS identity and one allocation, consuming the same freshly checked plan.
5. Allocation expressions and individual property nodes carry original sites
   to separate printer position events. No generated-text provenance inference.
   Success still requires the frozen tree and publication checks to close.

The property arena has unique syntax ownership; missing, repeated or orphaned
properties refuse. Definition OpIds map to PropertyIds, not fabricated statement
positions. The CFG, SSA values, block ownership and scope identities are unchanged.
Source regression specifications cover duplicate `__proto__` keys, 200/201
properties, reordered origins, shared syntax and forbidden RHS inlining. They
remain uncompiled/unrun under the testing pause; integration is not behavioral
or real-corpus acceptance.

Buffered objects, arrays with holes/length, computed keys, later-produced RHS,
cross-block initialization, escaped receivers, prototype/descriptor mutation,
and closure captures remain separate required extensions. This initial domain
does not redefine T07 or the corpus-wide goal around easy empty-object examples.

## Round 75: evaluation-input refusal evidence (2026-10-15)

This increment changes diagnostics only. `EvaluationPlanCause` retains the
original `HoleProtocolError`, `CellEvaluationError`, `LiteralError`, or a typed
missing-shape cause under the existing `EvaluationError` and `kPlan` obligation.
The old enum values and resource/work classification remain unchanged. The
builder and verifier use the same diagnostic envelope; neither uses diagnostic
fields to grant admission. Both record-entry and route JSON, and
`abc_semantic --record-source`, retain the cause.

Subanalysis sites are fixed-size witnesses. An exception-scope witness records
only the innermost check that actually fails; successful iterations leave no
stale operation behind. Working and original PCs come from `ValueOrigin`.
A graph-wide refusal has no invented instruction PC. These witnesses allocate
no buffers, add constant work per existing visited operation, and do not change
any analysis budget or asymptotic complexity.

The three KeyMenu methods (o8/42040 m42490, o28/41167 m41622,
o15/20252 m20697 under `--language-source`) all fail
`LiteralError::kDefinition / kLiteralStagedStorage` at allocation op17, PC47.
The first two methods allocate an empty array at47, evaluate conditional
strings across branches80/116 and joins, define index0 at126, install the array
in an outer buffered object at133, then pass that object to a member call at144.
The o15 method uses lazy module reads: its corresponding branches are81/118,
indexed definition128, outer definition135 and member call146.
This reconstruction uses ABC instructions, not paired source. The old flags
for o15 still stop earlier at `ModuleEnclosureError=10`.

This is **not** an orphaned selection-consumption registration. `NativeBefore`
selects statement storage for the nonlocal initializer; `VerifyStaged` then
requires an already-buffered object. Its tree lowering relies on every assigned
name already being a writable own data property. An empty array has no such
property: replacing `stownbyindex` with an assignment could invoke an inherited
setter. `ExpressionForest` also has no standalone staged indexed-definition
projection. Merely allowing arrays in `VerifyStaged` would therefore skip both
an operation-semantics proof and tree/original-flow correspondence.

Per the round's stop rule, no admission is changed. A later increment must
prove a selection-aware array initializer event (allocation, predicate/selected
arm, phi value, indexed definition, completion/escape and exception order),
then verify its `ArrayExpr`/literal ownership through the tree and recovery.
That requires a cross-layer proof, not another opcode or block-shape case.
The selection must remain once-only, preserve earlier/later getter and call
ordering, and never expose the partially initialized array. It needs no new
source-language premise if those obligations are discharged.

CameraService o24/37520 m38333 is a separate staged-flow refusal. Its method
contains ordinary loops, including backedges1780->1323 and2134->1815. The
staged literal verifier currently requires its entire working CFG to be
acyclic, rather than an activation-aware construction interval. The diagnostic
is `LiteralError::kFlow / kLiteralStagedAcyclic`, with the method but no PC:
the failed check owns the full CFG, not either arbitrarily chosen backedge.
Replacing that proof requires construction-activation and escape/order facts
for cyclic flow; it is not part of this evidence increment.

## Activation-local staged construction in cyclic methods (2026-10-19)

The historical DAG path and its ordering stay unchanged. Only a failed whole-CFG
acyclicity check invokes the fallback in `VerifyStaged`. Both construction and
independent plan verification recompute it from the value graph, including
exception edges. Staged indexed arrays remain a separate unsupported storage
case; this change does not admit them.

Successful allocation and definition commits must form a dominance-ordered
chain. Define the unfinished region as the allocation's dominator subtree minus
the final successful commit's subtree. A shared iterative DFS indexes feedback
edge sources and targets in dominator Euler order. No feedback source may lie
in the unfinished region. No feedback target may re-enter a definition region;
returning to the allocation itself is permitted only after completion, producing
a new activation. Normal blocks containing the final write are included in the
re-entry check: re-entering that block repeats the write, unlike entering a
separate phased Commit node.

A path leaving the allocation-dominated region cannot return to a dominated
write without passing through the allocation again: otherwise the original
full-flow dominance fact would be false. Such paths can abandon a private object,
including through a catch shared with other sites. The existing use census still
rejects every observable use before the final commit, including exceptional phi
snapshots. No catch edge is omitted, and a final write's Before node is never
confused with successful Commit. Cycles remaining inside the unfinished region
still refuse; `caught.abc` exercises this conservative boundary.

The shared DFS and Euler prefix indexes use O(V+E+O+U) storage/work in addition
to the existing O((V+E) log V) dominance computation, with all buffers charged
before allocation. Each construction adds constant-time range queries, not a CFG
traversal. Budget exhaustion is a typed refusal, never an acyclicity result.
Tests cover fresh repeated activations, unfinished re-entry, repeated writes
without reallocation, exact budgets, and engine-output Node traces. Existing
private ownership, descriptor, scope, exception and recovery checks remain binding.

## Staged indexed commits across selections (2026-10-19, evidence first)

For o8/42040 m42490 the reported PC47 is the **allocation**, not the write.
The original normal-flow IR (`phases.size()==0`) is:
- PC11 op5 reads the global -> v23; PC19 op8 saves its member callee -> v26.
- PC25 op10 allocates buffered outer object v28. PC42 op16 defines its first
  field (u14/base=v28, u15/stored=v33, from the original `void` expression).
- PC47 op17 `ValueArrayAllocation -> v34`; copies v35 retain that same array.
- PC51..77 op19..29 read the original lexical/member and guarded module/member
  operands; PC80 op30 branches on u27/v45.
- PC82 op31 supplies string v94. The other edge reaches a second comparison,
  op43/v55 and branch op44 PC116, with strings v57 PC118 and v56 PC123.
- Phi v17 has u82=v94 on edge2, u83=v57 on edge5, u84=v56 on edge6.
- PC126 op48 `ValueIndexedWrite(kOwnStore,index=0)` consumes u39/base=v34 and
  u40/stored=v17, with a possibly-throwing exit to the caller and normal Commit.
- PC133 op50 defines the enclosing object's field (u42/base=v28,u43/stored=v34).
  PC144 op54 invokes saved callee u47/v26, receiver u48/v23, argument u49/v28.
The `kLiteralStagedStorage` check rejects array op17 because it only accepts
buffered object storage followed by named own definitions. The element's value
and array identity are otherwise represented; the issue is not a raw indexed Set.

Pinned semantics: `STOWNBYINDEX_IMM8_V8_IMM16` in
`references/openharmony/arkcompiler/ets_runtime/ecmascript/interpreter/interpreter-inl.cpp:5898`
uses the own-store IC and `SetPropertyByIndex<Status::UseOwn>` fast path (:5935),
then `SlowRuntimeStub::StOwnByIndex` (:5949). The latter forwards at
`ecmascript/interpreter/slow_runtime_stub.cpp:545` to
`RuntimeStubs::RuntimeStOwnByIndex` in `ecmascript/stubs/runtime_stubs-inl.h:790`:
a value descriptor with writable/enumerable/configurable true for ordinary
arrays is passed to `JSTaggedValue::DefineOwnProperty`; failure throws TypeError.
The own fast path stops prototype traversal (`object_fast_operator-inl.h:584`).
ACC is restored by the interpreter on success. Thus a fresh-array literal's
CreateDataProperty is the source operation; an ordinary indexed assignment is
not an equivalent projection in the presence of an inherited indexed setter.

The extension records staged indexed commits using the existing array
step/cursor equations. Allocation identity, final-write availability, no escape
and unfinished-activation cycles reuse LiteralPlan's shared analyses. A staged
array must acquire a complete existing selection/literal event-forest projection
before evaluation verification succeeds; there is no indexed-assignment fallback.
The tree keeps the allocation before element evaluation and the indexed own
commit after the selected value. Existing tree/original/recovery verification
must independently match every definition, successful commit and exception exit.
Diagnostic evidence: `build/review/staged-indexed/`.

Implementation: `IndexedArrayElement` is the constant-time cursor equation shared
with `BuildArrayInitializations`/its independent verifier. LiteralPlan pre-counts
and charges one `indexed_commits` table, then records each original operation,
stored UseId and before/after cursor. Its verifier derives the equations again,
checks Language element domains and complete coverage, and runs the unchanged
shared identity/dominance/escape/activation analyses. No construction performs a
new whole-CFG walk. Additional work and storage are O(operations + definitions),
within the existing O((V+E) log V) common flow proof.

The normal selection/aggregate route accepts this certified storage alongside
buffered objects. The independent evaluation verifier re-derives that route and
requires every staged array commit to belong to its complete native aggregate
projection. An incomplete projection keeps the located `kLiteralStagedStorage`
refusal; it cannot fall back to source indexed assignment. Buffered staged arrays
still refuse until their constant prefix extent/replacement evidence is supplied.
Phased staged arrays without a complete native aggregate route retain the gate;
no catch staging, dynamic-index or sparse-array admission is added.
Tree operands match selected RHS values at their actual property events rather
than treating them as values available before allocation. The existing native
array TreeFlow/original/recovery property ports retain own-definition identity,
order and throwing exits. Printer actions are unchanged.

`staged_indexed_array_test` covers complete native trees, independent cursor,
commit, domain, coverage and projection mutations, valid wrong-edge/early-read
negative graphs, register renaming, SSA copies and allocation/selection block
splits. `staged_indexed_activation_test` checks fresh activations across loops
and unfinished/repeated re-entry. Exact byte/work boundaries are tested at
200/201/400/800 elements. The measured unsplit literal-proof costs are:

| Elements | Construction work | Verification work | Minimum charged bytes | Retained bytes |
|---:|---:|---:|---:|---:|
| 200 | 258994 | 141915 | 820000 | 12204 |
| 201 | 260286 | 142623 | 824086 | 12263 |
| 400 | 517394 | 283515 | 1637200 | 24004 |
| 800 | 1034194 | 566715 | 3271600 | 47604 |

The pinned es2abc fixture produces three complete functions. It asserts the
original indexed definitions and their caller exception exits, then compares
234 engine-output/original-source scenarios in Node, including a hostile
Array.prototype[0] setter and an indexed-Set mutation that must be detected.
The three target records complete under --language-source. Under previous flags
o8/42040 and o28/41167 complete; o15/20252 retains the separate metadata-level
`ModuleEnclosureError::kContract` (lazy imports; no method/PC). No new premise is
introduced. Cohort comparisons and final acceptance logs are retained under
`build/review/staged-indexed/`.

## Object spreads whose sources contain selections (2026-11-21)

A staged object may retain an original `ValueCopyProperties` event during
planning. Publication requires a complete native initializer proof for that
object. The common selection analysis can propose an exclusively consumed
spread operand, including a direct keep edge. It retains each original phi
input, proves the branch operands and preserves lazy execution.

The normal selection domain owns the interval from the private buffered
allocation through the last own-definition event. Construction and independent
verification recompute the operand and effect order in opposite directions.
The result remains at the allocation's original statement. Later reads,
including a consumer's member lookup, keep their original positions. Any
provisional snapshot at the first implicit target becomes the original root.
The existing stages continue to prove storage identity, non-escape,
availability, distinct activations and original property events.

The extension uses the existing object groups and shared selection intervals.
Storage admission and the final native-only check visit definitions linearly.
The extension adds constant state per route and follows the existing bounds
for indexing and walking the selection domains. It uses project code and no
additional dependencies. Unproved native construction keeps the typed storage
refusal. The existing language source object-spread premise applies. The
descriptor and Proxy differential observations exercise generated and original
JavaScript in Node under that premise.

## Indexed array completion with saved operands

A compiler can allocate a private array before converting the result of
`length++`. Both the update and the own-index store read the converted old
value. When the existing native owner proof detects this extra observation,
the literal planner retries once with only the implicated standalone arrays
staged. Their original ordered conversion and update remain executable
source roots. Existing successful native placements take precedence.

For normal flow, the completion placement uses the literal plan's original
own-index cursor, private lifetime, escape, and activation proofs. A shared
dominator proof checks that each definition follows the preceding definition
and that every stored operand is available at the last commit. Operands
from operations must have an existing source temporary, including a verified
snapshot saved by a preceding independent root. When another staged
array supplies an operand, its own completion must precede the consumer.
The independent evaluator rebuilds the definition-to-allocation index. The
tree emitter and verifier place the complete native array literal once, at
the final original definition, retaining each original own-definition
origin. Fresh private ordinary arrays have writable length and no observable
intermediate identity. A dense `DefineOwnProperty` at a valid array index has
no language-level failure for that receiver. Normal-flow admission also
checks for selected handlers at the original events. The staged phased
placement proof remains a separate domain.

The fallback reuses the native verifier's canonical use census and performs
one alternate literal-plan attempt and one normal-flow dominance verification.
It indexes operations, array definitions and exception targets once and
performs no per-array CFG walk. The pinned
O0 and O2 fixture covers signed zero, other primitive lengths, BigInt,
effectful and throwing numeric coercion, getter and proxy order, original
exception identity, consumer receiver, and descriptors under an inherited
indexed setter.
## Computed data definitions with post-value key coercion

`DEFINEFIELDBYVALUE` receives an already evaluated key and value. A computed
property in standard JavaScript converts the key before evaluating the value.
When `LiteralPlan` establishes observable post-value conversion, the source
tree retains the verified order and the two original operands. The existing
Ark recompilation destination keeps its original property syntax. A strict
JavaScript destination with object-spread support can spell the same action as
`...(($key, $value) => ({[$key]: $value}))(key, value)`.

The original operands remain call arguments in the surrounding execution and
scope. The private arrow receives their completed values, then converts the
key in its single computed data definition. The temporary ordinary object
owns one enumerable data property. Its spread defines the same writable,
enumerable, configurable data property on the verified literal without a
second coercion, prototype mutation, inherited setter or ambient `Object`
lookup. The inner parameter names do not bind either original operand.
The existing source contract excludes observable allocation failure. Error-stack
formatting and frame text depend on recompilation.

The general action is only available for a checked own data definition with
no function-name setting. Accessors, methods, prototype assignment and
name-bearing writes keep their separate semantic obligations. Tree operand
verification checks the original values and definition, TreeStructure checks
the destination prerequisites, and RecoveryFlow retains the original
post-value callback and exceptional completion. The compact representation
reuses the original CFG, literal plan, bindings and traversal.
[ECMAScript object definitions](https://tc39.es/ecma262/2026/multipage/ecmascript-language-expressions.html#sec-object-initializer)
and [CopyDataProperties](https://tc39.es/ecma262/2024/multipage/abstract-operations.html#sec-copydataproperties).

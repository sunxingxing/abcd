# Array destructuring patterns

User-approved premise (2026-10-23, `LanguageSourceV10`, array-destructuring
acquisition): extends the for-of acquisition premise to array patterns. The
accepted difference is the step at which a non-callable `@@iterator` / `next`
throws. Close order and every other protocol step must be proven.

## Pinned emission

es2panda `compiler/base/destructuring.cpp` `GenArray` and
`compiler/base/iterators.cpp` (`Iterator`, `DestructuringIterator`,
`DestructuringIteratorContext`) emit, for `[e0, …, en] = rhs`:

1. Acquisition: `GETITERATOR; sta it; lda it; ldobjbyname "next"; sta method;
   ldfalse; sta closed; ldfalse; sta done; ldundefined; sta result`.
2. The context's protected region starts. For each element its `Step`:
   a protected region `lda done; istrue; jnez noClose; lda method; callthis0
   it; sta next; throw.ifnotobject next; lda next; ldobjbyname "done"; sta done;
   isfalse; jnez normal; ldtrue; sta done; ldundefined; jmp noClose; normal: lda
   next; ldobjbyname "value"; sta result; jmp end; noClose: ldundefined; jmp end`
   whose handler is `sta result; ldtrue; sta done; lda result; throw`. Then the
   element's default (`BranchIfStrictUndefined` …) and its target `SetValue`.
   A hole is a bare `Step`. The pinned frontend calls the same
   `DestructuringIterator::Step` for omitted and bound elements. It reads
   `IteratorValue` on a nonexhausted result in both cases.
3. Context end: normal completion `lda done; istrue; jnez end; Close(false)`;
   its handler `sta result; lda done; istrue; jnez rethrow; Close(true);
   rethrow: lda result; throw`.

`Close` is ECMA IteratorClose: on throw completion, errors from GetMethod/Call
are ignored and the original exception is rethrown; on normal completion they
propagate and a non-object result throws TypeError (Hole sentinel premise of
2026-10-16 for the caught close error).

## Increment 1 (O0 shape, pure bindings)

Admitted elements: holes and targets whose `SetValue` is a single register
store (`sta`) or `stlexvar`, with no default, rest or nested pattern. Such
bindings cannot throw, so an exception inside the context region can only come
from a `Step`, which sets `done` before rethrowing: the context handler is a
pure rethrow, and the normal-completion close runs exactly when the last step
left the iterator not done. Under these conditions the protocol is

    r = Acquire(rhs)       // GetIterator + cached next (may throw)
    v_k = Step(r)          // one IteratorStep with done tracking (may throw)
    Close(r)               // IteratorClose(normal) unless done (may throw)

with the binding stores of each `v_k` in between. Native `[t0, …, tn] = rhs`
represents this sequence when each step has a binding target, including a
private binding when its result is discarded.

`NormalizeArrayPatterns` (source layer, like `NormalizeGenerator`) matches the
exact pinned sequence with register-slot discipline, string keys resolved from
the regional pool, all branch targets checked, and no outside branch or handler
entering the region. It removes the protocol instructions and their try
regions and emits PC-keyed `PatternSite` certificates that the semantic lifter
honors (as it honors yield/await sites). Unmatched shapes are left untouched and
keep their existing typed refusals.

### Acquisition through register copies

The accumulator still contains the iterator after the first store. Up to the
ordinary `next` read, typed scalar copies can add aliases of that exact value;
inert instructions leave it in place. An unrelated read, effect, or control
transfer leaves the occurrence unrecognized. Aliases join the existing
normal and exceptional exit-liveness proof before any instructions are erased.
The folding path retains the original acquisition anchor and one cached
`next` lookup. Step results and close behavior require their own proofs.

### Optimized IteratorStep and IteratorClose

The fallback for optimized regions replays typed scalar, control, call and
property operations. Each step covers an already exhausted iterator, exhaustion,
an element and throws from `next`, result validation, `done` and `value`. It
checks the cached method and receiver, getter order, Boolean conversion and
exception dispatch. A retained element store must receive the step value on
every normal exit, including `undefined` on exhaustion. If the normal join
passes through pure scalar copies before the store, the same Step replay
verifies the extended continuation and records any changed slots for the
existing exit-liveness check. A live following step still requires the cached
next method. The last binding may reuse its register once no step can read it.
The original element store can update a declared parameter. Replay confirms
that it occurs only after the step's final observable event and writes the
same parameter on all normal outcomes. Its successful value and exhausted
`undefined` use the ordinary retained binding path. Hidden invocation slots
are outside the declared parameter interval. The working body keeps the
original store fed by the step result in the accumulator. The selected
exception dispatch also locates a following step after transparent copies.
A route that skips an earlier copy must still reach that same boundary and
leave the same element, or undefined, in every retained binding. Step replay
records which original copies are fed by its retained store, in physical
instruction order. The existing exit-liveness check selects only demanded
copies and their proven parents. An unrelated live value or an unresolved
carrier still prevents the fold.

A step can also reach its next protected operation through a pure conditional
continuation. Boundary discovery uses the original dispatch and is followed by
replay on the original edges. Replay distinguishes an actual yielded
`undefined` from exhaustion when a pure strict comparison observes it.
A default of `void 0` can disappear since it leaves the step result intact.
Replay can also certify an inert primitive replacement. The non-undefined
value must reach the target unchanged. Exhaustion, prior exhaustion and a
yielded `undefined` must all give that same target the identical primitive.
The proof still accounts for the original writes on every route. If another
live target observes the raw element or a different replacement, one synthetic
Step cannot publish both values. The liveness check therefore keeps the
original bytecode in that case. The default belongs to the Step certificate,
is checked against the projected literal and prints as a native element
initializer. Calls and other effectful defaults remain outside this proof.
The first step borrows an exact `undefined` register fact established by the
acquisition prelude. A
local accumulator store can serve as a result carrier even when the original
store is on an alternate normal arm. Every normal outcome must have the same
result in that slot, and exit liveness decides whether the original store or
dependent register copy must survive.

When steps share a literal, the step proof intersects stored primitive values
over all normal outcomes. A later default can use that value until a write or
retained binding invalidates its slot. The same liveness pass can keep a
temporary store as a dependency of the selected result. That temporary cannot
establish its own final value. If an integer is also used after the pattern,
the original load and store can survive when the retained accumulator is
unused until the next Step or Close and the original exit proves the integer.
The [default tests](../../../tests/integration/array_pattern_default.mjs)
exercise shared and distinct defaults, gaps, independent uses and exceptions.

Close checks the
equivalent outcomes for the `return` getter, call and result validation, as
well as the original throw taking priority. The anchor keeps its original
opcode, size and source PC. The lifter requires a matching fallthrough anchor
and assigns the certified protocol effects.

A normal close route can reach a later continuation after performing its own
register transfers. Replay the retained prefix from the state left by the
native pattern, and require it to reach that same continuation using only
nonthrowing scalar operations and control. The original exit liveness must
show that any differing slot is dead there. Accumulator differences use the
same deadness walk as the retained entry. Abrupt routes keep their original
dispatch and frame checks. This uses the existing liveness solution and
preserves the original contiguous fold. Declared parameters participate in the
same exit version comparison as local registers. Hidden invocation slots still
require an identity-preserving copy within the removed close corridor.

### Retained member assignment targets

An ordinary strict named or computed member Set can consume the element at
the verified step boundary. Replay checks that its receiver and register key
retain their incoming values on each outcome, and that the raw write dispatches
to the same array context. Pure target preparations can remain at their original
positions ahead of the step. The replay publishes the frame facts at the write
for both active and exhausted iterators. These facts include register copies
of the iterator acquired by this activation. Across routes to the shared
handler, each partition keeps only identities common to every matching write.
The existing close replay checks the original pending exception and the
receiver of both the return lookup and call in each active case. The
exhausted case must rethrow directly. When the strict rest collector's Set
dispatches to the context handler, it uses the same write-failure snapshot
and abrupt-close replay for its active write.

Final printing borrows the original assignment's member target. Inert base
and key reads can occur before the step in native destructuring. A retained
target preparation can also execute at this point when the final binding plan
proves its private definition has a sole matching read in the subsequent
member target. The base and computed key keep their original order. Retained
preparation code stays in the original order in the working body. The fold
replays the context handler for a throwing preparation before the step,
including both iterator states when a previous step can exhaust it. Pure copies
of the current completion flag stay in the existing step and close proofs.
A throw during preparation takes the original exception to the outer handler
after the proved IteratorClose behavior. Member targets with branches or
suspension in preparation, rest collection, and keys materialized by a separate
post-step operation need further representation.

Key coercion and the strict Set still occur on the yielded value. A private
Step result can be combined with the following Set when the binding plan
places its entire lifetime between those two statements with its sole read in
the Set's RHS. The final source projection keeps the retained target operands'
positions at the member target and preserves the folded owners' boundaries.

The normal continuation's destination is independent of the fold's physical
end. If every proved normal outcome reaches the same destination and a normal
route has an original unconditional jump to it, the fold may stop after its
last replayed instruction and retain that jump. The normal liveness query uses
the jump destination. Exception-region ownership and checks for external entries
use the physical fold interval. Routes with a retained tail or different live
destinations still require the independent continuation checks above.

Exit liveness tracks normal and exceptional writes separately. An exceptional
edge sees the frame before a potentially throwing instruction writes its
result. The incoming single-entry corridor establishes exact identities for
register and accumulator copies. One forward cursor serves replay attempts in
instruction order. A normal-completion write replaces the version of its
destination, so a getter or call can change the accumulator without discarding
identities of saved registers. Branch targets, handlers, suspension and unknown
effects end the cursor's facts. When those facts are insufficient, checked
replay can prove an equality between two entry slots along all original
predecessors. It follows typed copies backward, treats exceptional edges as
observing pre-write registers, and requires a grounding copy on incoming
paths. Distinct invocation slots and unproved writes cannot supply equality.
An identity whose representative has been overwritten cannot discharge a
restore. The acquisition can omit a register copy only when it leaves both
the register and accumulator unchanged. Step replay borrows the cursor's
identities and retains any changed values for liveness. Only a write reaching
the next normal step invalidates the incoming identity there. At the shared
catch entry, close replay first uses snapshot identities proved by every
throwing outcome of every step. Other incoming facts conservatively account
for writes on either completion. A restore of an outer-frame slot is removable
only when the original value is preserved. When the close replay sees two
different external origins, it can use the all-predecessor proof only if both
origins still refer to unchanged entry values. Otherwise the original liveness
obligation remains.
The raw CFG still supplies interior entry and enclosing catch checks. Replay uses a
constant number of protocol outcomes and indexed lookups over each region.
The entry equality query and exit liveness share one lazily indexed original
topology per method, with equality results memoized by entry and slot pair.
Replay exit liveness packs each tracked register into one bit and propagates
only changed instruction/word pairs over the existing predecessors. An
exceptional successor observes the pre-write register state. Untracked bits
outside the final word stay clear even when an instruction's reads are unknown.
The legacy parser retains its single-word adapter and hands wider candidates
to replay. Replay storage scales with the number of original instructions
times the number of words required for the tracked registers. Candidate
discovery and exit checks still run per fold.
Optimized replay queries only the actual selected exception edges that leave
the removed range. A retained catch may restore an outer slot before rethrowing
to a catch that reads it. Its earlier liveness already includes that overwrite.
An outer catch directly reached from a removed instruction keeps every tracked
live slot. Replay can keep an already yielded element's copies along the
normal prefix of the next Step. The projected Step follows those writes.
Any other removed write to a live slot must be equal to the incoming value
on all original predecessors, including internal exception edges. The batch
of copy obligations shares the existing entry-equality solver and edge index.
The older adapter continues to check enclosing catches with its single-word
liveness result.

Candidate discovery still needs an identifiable protected step continuation
and the existing whole-fold entry and region boundaries. Non-identity
defaults and binding effects outside the proved targets
require additional proof. The default-optimized loop fixture
compares calls, getters, throws and small iterables against native JavaScript.
The O0/O2 async loop fixtures also compare explicit catches, rejected awaits,
early exhaustion and both iterators' close effects. Replacing a restored value
with a different live snapshot in the O2 fixture prevents the fold. The projected
loop fixtures place a throwing property read, argument evaluation and a receiver
call between the outer saves and inner acquisition. Mutation checks replace a
save source or overwrite the saved version before that call.

### Nested array bindings

Process acquisitions in reverse instruction order so a parent can borrow an
already verified child interval. A nested acquisition must consume the exact
Step result, including the exhausted route's undefined value. Child inputs
must be self-contained, and retained stores must preserve the enclosing
iterator, state flags and any still-needed next method. A captured element
can travel through inert copies before its lexical store. The step proof
checks the value at that store.

Each child handles its own IteratorClose. A child failure reaches the parent
as a binding failure, which closes an active parent and propagates the original
error. An exhausted parent propagates directly. A failure during the parent's
own Step follows its separate suppression path. The same original predecessor
index checks restored registers at close entry and inherited copies at all
throwing bindings. A retained child write invalidates a saved alias. Exit
liveness still checks earlier discarded writes.

Only maximal intervals own fold ranges. Each retained site keeps its own
original position. The source projection uses an explicit stack of record
identities and the binding plan's committed transfers. Closing one record
before acquiring the next leaves two independent patterns. Nested rest
collection, a default on the nested iterable and externally observed partial
writes that lack an exception snapshot remain outside this projection.
The [independent compiler test](../../../tests/integration/array_pattern_nested.mjs)
compares values, receiver identity, getter order and competing close errors.

## Increment 1b (source)

Pattern actions are ordinary effectful operations through evaluation, tree
construction and verification (`ArrayPatternExpr`, record operands typed
`kPatternRecord`). Native syntax is a printer projection only:
`PlanArrayPatternSurfaces` accepts a run of retained ExpressionStmts, contiguous
in one block, `r = Acquire(e)`, then each `t_k = Step(r)` / `Step(r)`, then
`Close(r)`. A private Step result store may be omitted when the following
retained binding consumes its exact RHS through the committed binding plan.
When a private result remains materialized, the same scope-use proof may
associate its sole read with an inner acquisition's iterable. The inner
acquisition still needs the enclosing Step's result, with no default and no
intervening effect. The source projection folds the private store while
preserving both iterator records and their close order.
Other projections that move or replace pattern operations, including loop
header moves, still prevent the surface from being used.
The surface may cross a private exception save whose removal was committed by
binding recovery, provided it carries no forwarded evaluation or frame marker.
A retained save may disappear only when the shared exception proof finds an
earlier dominating write of the same runtime value to that slot, and the
current read and write complete normally without user effects. The saved value
remains available to its handler throughout the run. This also applies to a
save before an inner acquisition. A save outside the pattern stays at its
original position. With
no remaining intervening effect, the run is `[t_0, …, t_n] = e` under the
approved premise.
Each discarded step gets a private name through the existing family naming
plan. ECMAScript elision skips `IteratorValue`, so printing a comma would lose
the Ark getter and its exceptional completion. The targets print as one
declaration when every bound target is a `let`/`const` initializer of distinct
storage (`const` only if all are `const`). A mixed run uses the committed
binding plan's first-use and exposure facts. Each new target must be distinct
private compiler storage whose first located occurrence is its own step and
whose uses are all located. The same block introduces those names before the
native assignment. The assignment then writes every target in step order,
including across iterator effects and abrupt completion. Existing assignments
continue to use their enclosing bindings. A private block supplies initialized
`let` bindings for any discarded steps of an assignment.
The name plan reserves the generated prefix against existing names in the
family and its enclosure. Any other run leaves its nodes unprintable (typed
refusal).

### Object bindings inside an array element

A nested object can consume a Step result through the accumulator or through
verified temporary transfers. The typed continuation checks each named Get
receiver against that result and retains its original Get and binding writes.
The Step proof preserves the cached next method when the continuation reaches
another Step. If the continuation reaches Close, it can reuse that register
for the element or a field. Close verification includes the exception from
each nested Get, with any intervening binding writes accounted for before
using handler facts. The exit liveness proof still checks the removed writes.

The source projection groups these named reads only when the element storage
has no other uses, or when a committed replacement supplies its sole read.
The nested target retains the property order and binding scopes. An
independent object destructuring after Close remains a separate source
operation. Computed keys, effectful defaults, empty patterns, and additional
member assignment effects require their own representation and proofs.

### Carried lexical bindings

The source projection can consume a carried-slot write when the original
flow certifies the write and the binding plan identifies the element's Step
as the wrapper's operand. It preserves the assignment in the native pattern
through a private setter target. Preparing the reference allocates an
unobservable object under the source contract. Invoking the setter constructs
the checked one-element array and writes it after the Step and any default,
before a later Step or Close. This preserves the distinction between an
uninitialized slot and a slot initialized with undefined.

The projection keeps the original wrapper and write spans. It reserves the
private parameter with the existing generated binding names. Other captured
declaration forms and combinations with rest need their own proof of the
write and any intervening effects.

An element assignment can also have checked local stores that publish its
exception snapshot before the next Step or Close. The surface can print the
assignment and those stores in a private setter using their original order.
Inert value reads and normally completing stores use the committed binding
plan. Updates to frame markers or other intervening observable work require
an independent placement proof.

## Rest element collection

The pinned `destructuring.cpp` `GenRestElement` allocates a fresh array,
starts a numeric index at zero and executes another `Step` on each iteration.
`STOBJBYVALUE` performs ordinary strict `[[Set]]`, so inherited index setters
can observe that write. Under the pinned `DestructuringIteratorContext`, a
setter throw closes the still-active iterator and preserves the original
throw even if getting or calling `return` fails. Errors from `Step` leave
the iterator exhausted for this close decision. These cases share the fixed
element proofs for the cached receiver, method, result check, and getters.

Some older bytecode sends a throw from the strict Set to the Step handler.
`StepReplay` checks the actual exception dispatch and replays that throw from
the store through the same handler used for Step failures. The common facts
must survive every throwing path. `CloseReplay` then verifies that the
exhausted partition propagates the original exception without reading or
calling `return`. The boundary and liveness checks still apply to the full
pattern. The native `for…of` surface would close on this indexed write, so the
normalizer keeps the original body and reports a typed surface gap. A class
member can use the existing partial output route when the checked gap matches
its iterator-close failure. Recovery still needs a surface that can express
the original no-close behavior.

The replay checks one successful cycle inductively. It preserves the cached
iterator facts, the fresh collector identity, and the advance of a numeric
index by one. Zero and one may come from exact copies and earlier stores.
The actual indexed write identifies the incoming cursor slot. Its zero fact
comes from the allocation prelude or the existing all-predecessor query at
the allocation anchor. A separate zero-valued slot cannot identify the
cursor. Backedge validation uses the physical incoming slot and exact copies
made within the cycle. An equality confined to the preheader cannot prove
that a different slot carries the updated cursor on the next iteration.
The same original predecessor index and backward copy solver serve entry
equality and constant queries. Actual dispatch, pre-write exceptional
register state, and enclosing exit liveness still decide which instructions
can be removed. The grouped close proof checks every `return` outcome after
an indexed write fails. Exhausted success takes the normal continuation
without `return`. The existing `ArrayPatternExpr` plan represents the
collection as a single terminal action. When the collector's zero or unit
initializer also feeds a live local after the pattern, the prelude replay
records the exact literal and scalar copy dependencies in the same retention
plan used by fixed Step results. Only the final local version can survive.
Normal exit liveness selects its dependencies and keeps their original
instructions. Enclosing exception liveness still rejects an observable
removed write. An entry value used solely to prove a cursor cannot supply
an unproved retained copy.

The collected array may initialize a lexical cell. Replay both exhaustion
routes to the same original nonthrowing store and require its operand to
be the collector. Keep its original instruction and environment address.
Optimized bytecode can read the collector directly. Other lowerings park
it in a temporary register before that write. Those register writes may
disappear only when the existing normal and abrupt exit checks show they
have no independent observer. A closure created before collection still
sees the original uninitialized binding until the retained store executes.

Independent integer setup can also occur in a fixed Step's normal
continuation before its lexical or member binding. The continuation replay
proves the element after the original save and reload, including exhausted
and undefined outcomes. A setup write can survive when normal exit liveness
requires that slot and the original predecessors agree on the same integer
at the exit. The original save, setup and reload retain their physical order.
Other retained operations may neither use that register nor run between the
save and reload. The existing abrupt-exit check also applies. The retained
instruction effect check runs only for folds with live values left to prove.

The rest surface uses a native `for…of` and explicit indexed assignment in
a strict context. Native rest would define own properties on other language
runtimes. Earlier fixed elements still read `value`, including elisions, and
unvisited bindings receive `undefined` after exhaustion. Only independently
proved private declarations can become writable local temporaries ahead of
the loop. Their committed scope/exposure facts exclude callbacks that can
observe the earlier initialization. The binding planner keeps the collection
and its iterator-record producer at their statement owners. The existing
family name reservation covers the collector, cursor, and element names.
When a lexical declaration is first used at its own binding inside the
contiguous run, its result can also be staged until the collector exits.
The declaration keeps its original block and kind. The final binding plan
must know the closure creations and prove none can expose the binding
before or during the run. Unlocated references and early captures prevent
staging. The staged results have independent generated names. Existing
assignment targets still receive their writes at the original steps.
The binding plan can remove a private constant store between fixed steps and
collection. The pattern surface can cross the omitted statement only when
its effective evaluation is also proved inert. An omitted effectful value
may still execute at a different owner and cannot supply that proof. When
the collection result itself is discarded, the surface still runs the full
loop and strict indexed writes. It only omits the final result assignment.

Some bytecode dispatches a strict rest write to the step handler. If replay
proves that the handler marks the iterator exhausted and propagates the write
error without reading `return`, the normalizer retains the bytecode and hands
off the typed gap. A destination that provides the existing exact iterator
acquisition, object check and receiver-call bindings can recover those blocks
with the phased lexical layout. The raw route verifies the original effects,
handler placement and rethrows before publication. Ordinary export keeps the
typed gap, since a throw from an indexed assignment in a native `for…of` body
would perform IteratorClose.

Current replay requires a single collector and an original result store in
the bytecode. Multiple live alias carriers, effectful targets
and initialization observable by an early capture require another proof. The rest loop creates
no independent graph and adds a bounded set of replay outcomes per admitted
collector. Backward queries account for their visited instruction/slot states
with the existing memory and timing guards. The integration regression compares
strict indexed writes, empty and short input, elisions, abrupt step and
setter behavior, and independent outer catches on API 12/18/24 O0 and O2.
The protected-store variant of the O2 fixture moves the existing write under
the Step handler. The proof must report that write's original PC. Changing the
handler to leave the iterator active prevents admission of that gap.

## Protocol coordinate composition (2026-10-26)

Array-pattern folding compacts **working byte offsets**, not just instruction
indices. The parallel `source_pcs` vector still names immutable original byte
offsets. Earlier async/generator normalization has already compacted the body;
its `AwaitSite.pc`/`mode_pc` and `YieldSite.pc`/optional `mode_pc` name that
intermediate working body. They must be relocated again after folding.
`AwaitRegion` and `YieldRegion` are original-coordinate evidence: resume,
rejection, continuation, and yield RETURN-route fields must **not** be rebased.
Any such original anchor retained in the intermediate body must survive the
subsequent fold. Original protocol instructions already removed by their owner
are not invented as new working instructions.

`protocol_rebase.{h,cc}` joins the two monotone original-provenance streams and
establishes an injective input-instruction to output-offset map. Its producer
and verifier check surviving opcode/operands/branches, primary anchor origins,
exclusive claims, mode order and selected catch identity (including handler
type, through mapped handler origins rather than renumbered TryIds). Fold ranges
cannot absorb an anchor or split a retained await/yield suspend-to-mode interval;
deleted anchors never map to a neighbouring instruction. Invalid maps/anchors/
dispatch produce typed refusals; byte/work exhaustion retains its typed limit.
The file reader converts invalid fold composition to `MetadataError::kRead`.

The composition and independent verification run unconditionally before any
phased input consumes the streams. Ordinary async, `NormalizeConcurrentAsync`,
generators and async generators use the same call. There is no legacy-first
retry for this soundness fix. New work is
O((I+T+H+A+Y) log(I+T+H)), with prepaid linear mapping/claim storage and bounded
shared dispatch scratch; this does not change the older pattern-discovery bound.

The original `array_patterns` fixture's `awaited` destructures **after** its
only await. Folding therefore removed no instruction before either retained
await anchor, so the stale-coordinate bug was not exposed. The new
`normalized_protocols` fixture covers patterns before/between/after awaits,
multiple folds, rejection/catches, generator NEXT/THROW/RETURN and value/error
identity. Unit mutations cover removed/split anchors, corrupted input/output
mode mappings, cross-stream collisions, original RETURN routes, and changed
catch destinations, plus exact/exhausted grants and 200/201/400/800 scales.

Remaining independent gates are explicit negative fixtures: the current async
generator owner refuses these raw array-pattern protocols with
`FunctionEmitError::kKind` before folding; concurrent async reaches folding and
remaps its awaits, then `VerifyConcurrentAsync` refuses its existing pre-fold
one-to-one body correspondence (`ConcurrentError::kCorrespondence`). Neither
publishes stale certificates. Extending those owner proofs is separate work.
No new source-language premise or opcode admission is introduced.

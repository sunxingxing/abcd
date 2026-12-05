# Certified lexical environment renewal

The phased source route retries only `EnvironmentFlowError::kAmbiguousJoin`.
Ordinary `AnalyzeEnvironmentSites` agreement and `EnvironmentIndex` physical
identity remain unchanged. This is a proof extension under the existing
`language_source_v10` contract, not a source-language premise.

## Pinned lowering and ownership

`ets_frontend/es2panda/compiler/core/envScope.cpp`,
`LoopEnvScope::CopyPerIterationCtx`, snapshots all lexical slots, departs the
old environment, allocates a replacement and restores the snapshot. In
`ir/statements/forUpdateStatement.cpp` this precedes the update expression.
For-of/in and while instead create their body environment on entry; their
existing successful source routes are retained.

The analysis owner is `analysis/environment_renewal.{h,cc}`. It consumes the
unchanged exception phase graph and its register SSA. It builds a separate
sparse environment-token SSA using the common IDF/rename implementation.
Tokens identify entry, successful allocation and edge-qualified phi states.
Allocation tokens retain their actual parent tokens. Phi edges use original
phase successor ordinals, including after resource-edge projection. Physical
allocation definitions are retained separately; a binding-family projection
never equates their runtime instances.

The certificate contains physical allocations and ancestry, current tokens,
renewal departures/allocations, slot read/save/restore witnesses, and complete
instruction/exception coverage. Each transported slot has either a verified
body-reset declaration Commit or a phase witness that prevents erasing its
transport. The same sparse cell-state SSA supplies both classifications. Register/phi copy
identity is solved with a directed three-point lattice; a mixed phi cannot
silently equate its distinct inputs. The copy corridor is checked over the
exception graph, allowing register copies and block splitting while refusing
interfering writes or callbacks.

## Restore frontiers

A slot-matched snapshot and restore demonstrate the value on that transfer
when it executes. They cannot certify that every path executes the store.
Starting at the successful replacement allocation Commit, the proof visits the
portion of the copy corridor that retains the same environment token. An
original ordinal records an edge leaving that corridor, crossing its first
environment observation, or dispatching an exception. Terminal phases and
exceptions propagating to the caller carry no ordinal. Any exception from the
replacement allocation itself occurs before its successful Commit.

Each frontier records the number of distinct restore Commits executed on
every path to its source. A restore Commit cannot be reached before this
allocation. Therefore an original path avoiding it from the allocation can
be prefixed by an entry path to the allocation that also avoids it. Dominator
intervals give the mandatory restores for each edge in one preorder sweep.
A separate forward corridor census and the sweep take O(N + E + T) additional
time and storage, with T the number of transfers. Per-slot graph walks occur
only in the small test oracle. This proves partial and complete exits
independently of block splitting and without granting a source scope.

## Carry loop placement

The carry placement proof takes an original loop header and a carried family.
The first allocation Commits and the completed restore exits supply the
activation edges. Forward reachability checks normal and exceptional
continuations up to the header or the loss of that dynamic environment.
A private ordinary load or store of an affected slot before this cut uses the
pending generation. A capture, direct environment observation, or second
activation before the cut still rejects. Reverse reachability from the header
and the pending accesses proves that every incoming path crosses a designated
activation edge. An access reachable from both pending and installed
generations cannot select a single source binding. Other slots retain their
own lifetime and handler paths can retire the environment without reaching
the header.

The source checker rebinds the certificate to the actual loop statement
through its checked loop origin and independently rebuilds the generation
classification from the original phases. Exact accesses use the same boxed
read and write syntax as the installed binding. The checked evaluation plan
can still elide an initialized read that has no observable consumers. The
forward and reverse worklists each visit a phase a bounded number of times
per family. Slot lookup is indexed and all accesses share the reverse walk.

The cut preserves scope observations. It does not move the original snapshot
across calls, grant a new slot value, or authorize emission. An old closure
can write its own generation during the update and the new one must retain
the earlier snapshot. Source placement still requires the separate
snapshot/update, captured read/write and complete source verification.

## Body-reset projection

The carried slot value must be unobservable before the next initialization
Commit, including through captures, handlers, departures and loop exits.
A sparse cell-state SSA records resets separately from ordinary stores and
checks both directions:

- Every actual read/capture must see an initialized current generation.
- The declaring store must see only a reset, not a prior store. This proves
  exactly one declaration execution per generation, rather than static
  dominance alone; a back-edge that revisits initialization without renewing
  the environment refuses.

The source emitter uses the existing deferred-declaration mechanism to emit
`let x = init` at the actual initializer inside the loop body. The renewal
certificate authorizes crossing the old allocation's loop boundary; ordinary
deferral still forbids that move. Phased import projects the certified reset
snapshots, restores and scalar copies from the live working IR. Original
instruction and phase identities remain available to independent verification.
The same closed-use proof applies to ordinary values, `undefined` and Hole.
Actual accesses and observable carries keep their binding obligations.
Cross-layout slot transfers whose native storage correspondence does not close
remain typed `kSlotMap` refusals; coherent scope-wide renumbering is tested.

A short-circuit decision can skip the declaration on its way to a shared
abrupt arm. When the other arm is a private terminal region, the source
layout keeps that arm inside the gate that declares the cell. The exception
projection reads the renewal initializer index at the actual lexical store.
The control planner carries the declaration requirement in its existing
follow-tree queries for linear and regional prefixes. It reuses the terminal
region proof to keep the private continuation inside the decision. Each
predicate keeps its original edge copies, and the tree checks the declaration,
capture scope, and exceptional route independently. The source still creates
a distinct binding each time the loop activation reaches the initializer.

The initializer's operand/effect order and successful Commit remain owned by
the ordinary evaluation/operand/flow checks. Capture cells and complete-family
write checking retain their original obligations. Before-initialization
captures that cannot be proved safe remain refusals.

The renewed allocation can fail after departure. Only the existing source
resource-failure exclusion permits relocation to native binding activation.
The certificate retains excluded resource arcs; original recovery also keeps
its typed resource-completion coverage, including propagation to the caller.
No user-code exception is excluded. Raw `kObservable` analysis refuses this
projection. Exception input, local and capture analysis independently recheck
the supplied projected environment view against the immutable certificate.

Newly admitted cleanup/finally paths can expose over-approximated caught Hole
payloads. Only on this renewal retry, the source owner reuses the existing
activation-safe guarded catch-payload proof. It narrows certified throw-to-Catch
dependencies, never the payload globally; its existing independent verifier
and final-tree evidence remain required. No new finally recognition is added.

## Independent checks and costs

Phased import checks evidence identity and environment correspondence.
Working value-environment verification rebuilds the certified binding view;
cell plans, initialization and capture planning use that checked view.
Evaluation, operands, origins, tree flow, family writes and recovery replay
the immutable proof. Recovery additionally checks native declarations, their
initializer Commit correspondence and repeated lexical scope, then compares
trial binding units against that source scope rather than an unrelated initial
physical allocation. Removed output remains covered by cell/binding evidence
or explicitly excluded resource completions. A separate capture may also
require an ordinary deferred declaration. The cell evaluation plan merges
these requests into the certified declaration table. Matching requests can
share a store. A conflicting store fails before publishing any new entries.

For N/E phase nodes/edges, U scalar/lexical uses and K actual
transfer/phi/capture incidences, the additional proof targets
`O((N+E+U+K) log(N+K+1))`. Cell-state SSA uses complete phi placement: pruned
per-binding liveness walks were measured to become quadratic and are not used
here. Shared dominators, sparse adjacency and monotone worklists avoid per-cell
CFG walks and dynamic-iteration enumeration. Vectors, retained retry inputs,
SSA/index grants and simultaneous scratch are charged before allocation;
pathological work/storage receives typed limit failures.

`tests/isa/environment_renewal_scale.py` compiles real O0 methods with
100/200/201/400/800 captured cells and bounds charged work per N log N. These
include wide lexical/environment formats. Mutation tests alter owned semantic
bodies/certificates, never input ABCs. They cover slot/source corruption,
interference, phi/parent/generation/Commit/coverage corruption, repeated
initialization, limits, renumbering, extra copies and block splitting.

## Deferred

Captured header-copy loops deliberately refuse with `kSourceScope`, retaining
the original ambiguity and join witness. Their native initial per-iteration
copy and update/continue lifecycle need a separate source-scope certificate.
There is no header-copy emission in this increment. Existing loop syntax for
uncaptured register counters is unchanged.

Physical copies can also carry observable body slots. In
`tests/fixtures/isa/environment_renewal/late-capture.js`, O0 and O2 both
register a callback before the current iteration stores its result. The
callback retains a guarded read of that slot. A synchronous call observes Hole
on the first iteration and the previous value on a renewed iteration. A
delayed call observes the binding of its own iteration. Recovery requires both
the original initial state and the later copy at the fresh allocation boundary.
Moving the declaration to the later store would change the second iteration.
The O0/O2 fixture exercises this refusal through the record source route.

The analysis now keeps carried slots and their failed reset witnesses alongside
the existing token, allocation and transfer certificate. The certificate
verifier recomputes that partition from the original graph. Both source
projection and replay of evidence attached to a projected source graph refuse
a certificate containing any carry with `kSourceScope`.

Carried-slot publication requires the following ownership checks.

1. The original exception-phase graph and environment-token SSA establish the
   active generation at each allocation, snapshot, restore, load, store and
   creation. A source plan must identify the original first allocations and
   distinguish an initial Hole from a restored value, including a restored
   JavaScript `undefined`. The transfer certificate alone does not establish
   which paths have completed restoration when a use executes.
2. Capture and family-write plans must attach the slot to the dynamic binding
   selected at the creation. An old closure may run or write during a later
   generation. Writes after a snapshot must update the old binding without
   retroactively changing the copy. The guarded load in the child must keep
   its own call-time dispatch, including synchronous reentry before any
   same-generation store.
3. Source control and the tree must own each generation transition. A native
   lexical `for` copies bindings before the update on normal completion and
   targeted `continue`. Entry, update, normal and abrupt edges must agree
   with the original transfer witnesses before that syntax is available.
   The first lexical generation need not be interchangeable with a binding
   used by the initializer.
4. Recovery independently checks the emitted binding scope and initialization,
   transfer placement, actual captured symbol and guarded exception site
   against original Commit and edge identities. Printing consumes those
   checked owners. A slot that may contain Hole needs private representation
   and a verified guard, rather than an unguarded symbol access or a default
   value.

The source representation probe keeps the carried value in a private local
and opens a fresh lexical binding for each iteration. Its guarded closure read
uses a private Hole identity and a native TDZ read on the Hole branch. This
raises the intrinsic error even if the global `ReferenceError` is replaced.
The pinned SDK emits `throw.undefinedifholewithname "result"` for the guard
in both O0 and O2. The exact spelling can come from the original named guard.
The prototype matches 2,560 Node traces against an independent interpreter of
the pinned O0/O2 late-capture disassemblies. The traces cover synchronous
reentry, retained callbacks, failures during registration and loading, and a
carried JavaScript `undefined`. The fixture has no callback that writes the
carried slot. Source admission still requires exact snapshot/restore placement,
guard dispatch and closure-write ownership for those paths. The experiment
is archived under `build/review/codex-array-continuation/source-carry-probe/`.

For a guarded value used as a call argument, the guard must stay after the
original property lookup and earlier argument evaluations. A second probe
places the native TDZ in the guarded expression itself. A named class expression
whose heritage reads its own still-uninitialized binding raises TDZ during
heritage evaluation. The JS probe preserves lookup, receiver, earlier arguments
and returning value identity. The pinned SDK emits the original named Hole
throw at that position in O0 and O2, and the expression form also passes all
2,560 late-capture comparisons. Source planning would require the original
guard spelling to be a valid binding in the output language and must verify
that the guard remains at the exact argument position. The probe covers JS.

The original 212 method's environment token at PC 2977 joins initial
allocation PC 2973 with the replacement at PC 3146. The replacement also
reaches the catch-side token join at PC 3171. Source activation must check the
catch path as well as the loop re-entry path. The raw join witness is recorded
in `source-carry-probe/record-212-generation-join.log`.

A write-capable escaped closure makes the distinction between a copied value
and its previous cell observable. In the writable-capture O0/O2 fixture,
registration in the second iteration writes to the previous callback's
binding, then reads both bindings. The old callback sees the write, and the
current callback sees the value saved before the write. An independent
disassembly interpreter agrees with the reference on 2,048 scenarios and
exposes the shared-cell mutation. The regression is pinned to the current
typed refusal and enables the behavior comparison when source is available.
A private immutable wrapper for each stored value also passed the reference
check. It lets the child capture a single binding while keeping a genuine
`undefined` distinct from Hole. It would add a private allocation at each
write and requires projection of every access before it can be used.

The writable-update fixture places an effectful update after the original
snapshot and restore. The update calls an escaped writer for the old
generation. Moving the read that takes the snapshot to the next header changes
the synchronous read there even with a fresh binding on every iteration.
An independent interpreter of both pinned disassemblies verifies 6,144
scenarios and catches delayed copying as well as shared binding identity.
The source declaration can read a value already saved at the original
snapshot. A proof that the new binding is unobserved before the header does
not move that snapshot across the update.

The working cell plan now records reset and carried bindings separately. A
reset has an exact working initializer. A carried binding keeps its original
observation witness and rejects a deferred declaration at the first store.
The loop certificate maps each carried transfer to its raw snapshot, raw
restoration Commit and retained working restore operand. Capture validation
follows the actual creator edge and keeps the original family, slot and
source symbol through each forwarding closure.

The JavaScript expression component uses `void 0` for Hole and a private
single-element array for an initialized value. An array element preserves
anonymous RHS naming. A write replaces the wrapper, so a saved wrapper keeps
its payload when an old closure writes during a subsequent update. The guard
uses the original spelling at the exact throwing expression. The source owner
prepares one private pending binding per slot and resets it at each original
initial allocation. The actual loop body declares the fresh local from that
pending value. Tree correspondence checks the allocation statement, relative
entry order, private uses, and the exact saved operand at the original restore.
The original flow verifier still needs to couple the private wrapper's effects
to the original lexical events and certify the complete child read/write chain
before publishing this source.

Nested iterator-close completion ports, including the service and DataDriver
records, are separate work. No iterator ownership or completion policy is
changed here.

## Catch re-entry with observable frame ancestry

The capture transition lattice tracks whether any selected exceptional edge
has executed. Subsequent crossings stay in that state. Actual frame pushes
and pops still participate in a bounded join, so a repeated close can prove
the same chain at an observation while a changing ancestor remains varying.
The source marker and receiver checks skip the same comparison edges that
the close proof established as inactive. A Phi operand on such an edge can
be ignored only after checking its physical source, ordinal, and target.

A varying observation also retains one path's chain and its traversal length.
Push and pop transfer that chain together with its widened state. Diagnostics
prefer the first witnessed invalid access along the path, including when a
backedge would otherwise give a later access a smaller bytecode PC. Native
source recovery still requires fixed chains and checks the selected cells and
effects independently. A fixed chain can also lack the frame requested by an
access. Check fixed and varying observations after the transition before
attempting source return-marker placement, so a marker gap cannot hide the
original out-of-frame access.
The diagnostic combines the witnessed depth with the original ordinary
class creation's frame prefix from the creator's existing environment index.
A module entry identified by the record loader begins at `GlobalEnv` under
the pinned interpreter (`PandaFileTranslator::GenerateProgramInternal`). An ordinary
buffered class creation passes its current `state->env` to the member closures.
A lexical access following that chain as far as `GlobalEnv` violates the
`LexicalEnv` requirement of the pinned load/store handlers. A static witness
does not establish that earlier operations complete, or how an unchecked VM
build responds. Unknown creators and projected creator environments leave this
diagnostic absent.

The demand proof for unobserved environments applies to a suffix that can exit
without using the frame. A handler that pops an environment and continues the
loop can leave a different parent for the next allocation. The next lexical
read, write, or closure creation may then observe a different cell.

For `VCDataHelper.ts` method 9099169, the original catch starts at PC 5557.
Body exceptions such as PC 4418 enter with two local frames. The return path
pops at PC 4470. Its iterator-close rethrow at PC 5406 and result check at
PC 5455 enter the same catch with one local frame. PC 5732 pops again before
the backedge to PC 130. The subsequent allocation at PC 180 installs a fresh
frame over that path's actual parent. A read at PC 562 requests depth 2, slot 0.
The pinned interpreter's `EXCEPTION` preserves the current frame environment
when dispatching to a handler in that frame.

The regression in `tests/integration/lexical_close_reentry.mjs` compares an
independent model with the merged-module SDK bytecode in the desktop Ark VM.
A throwing iterator `return` getter leaves the earlier advance function in
place. The catch pop makes the next captured write target the module slot. In
the fixture this turns the module's object into `NaN`, which a later invocation
also observes. A return call or result check that throws after the getter
succeeds leaves the new advance function installed. Past closures keep their
previous cells, including a writable iteration binding. Running the ordinary
source in Node and running the pinned ABC in Ark therefore produce distinct
traces. The fixture supplies the host call intrinsic to the executable model.

An environment proof for this case needs the current frame as a value selected
by original phase edges. Entry, successful push, parent selection on pop, and
phi inputs are distinct definitions. An exception uses the frame at its Before
port. Closure creation captures the selected frame at its creation, including
when the closure outlives one or more pops. A lexical access needs the ancestor
at the encoded depth and slot along that path. The identity of a synthetic
source declaration alone cannot prove those operands. Using the same
edge-qualified evidence in the bytecode and working value graphs avoids
solving two different environment topologies.

Ark-native iterator-close recovery already checks the call cache and completion
ports. Extending it to this case requires preserving the layout and ancestry
of the reachable frames, including retained slot order and escaped cell
identity. An explicit frame representation could preserve the same evidence
without a compiler-specific close expression, but still needs verified call
receivers and named TDZ effects. The regression's executable model establishes
the observed semantics for its three fixtures. Production recovery of the
observable frame alternatives is pending.

`EnvironmentFrames` now builds and validates the frame graph for unequal-depth
joins reached by the phased source route. It uses the same phase-to-SSA
adapter as scalar registers and places one synthetic state slot. A push or
pop defines this slot on Commit. The pop definition retains its input frame,
so parent selection stays symbolic through loops. The graph stores a phi input
for every incoming successor ordinal, including parallel edges and a method
entry combined with a backedge. Catch phases keep the incoming frame. The
separate validator checks reachability, updates and the phi inputs against
the original phases without running SSA placement again.

Storage is linear in phases, definitions and phi inputs. SSA placement uses
the existing dominator and IDF algorithms. The builder and validator share
the method's existing memory allowance. The older single-depth route
builds this proof only after finding a depth conflict and releasing its
scratch.

The proof now indexes reads, writes, closure creation and other environment
observations at their original Before phases. It cancels a pop of a known
push and keeps a phi as an operand when the path must choose the frame.
The existing `EnvironmentIndex` jumps over the known allocation prefix.
At its boundary the recorded SSA operand supplies the rest of the chain.
An observer retains a typed frame and relative depth. A slot use additionally
retains its encoded address and checks bounds on a known allocation.
Child capture addresses can compose with the creator's selector through the
same index. The work is linear in the frame definitions plus the common
ancestry-index cost per allocation and indexed slot lookup. There is no
walk of the phi graph for each access or captured cell.

The real method has 16 observations. The reads at PC 562 and PC 10032 both
select slot zero above the frame chosen by the loop re-entry phi at PC 132.
The function created at PC 22993 captures the current PC 180 allocation.

The framed importer now attaches that proof to the working scalar graph.
The common importer and independent correspondence check preserve the
original phase, operation, value and edge ordinals. Unresolved lexical
operands keep their original VM domains. This working owner cannot provide
the separate certified input used for executable source.

Partial class recovery accepts a checked frame conflict as a member omission.
It uses the validated class creation and method family and charges the failed
preparation before continuing. The emitted class identifies the omitted
member. Constructors still require a complete proof. The omitted method
needs source placement for the selected frame and a compatible iterator-close
scope and completion proof.

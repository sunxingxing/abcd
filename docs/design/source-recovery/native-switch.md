# Native switch and fall-through correspondence

2026-10-20; baseline `f5c62475`. No new source-language premise.

## Result and original-edge evidence

`o18/57687`, `m58255 handleMessage`, completes under `--language-source`.
Previous flags still stop earlier at `m57863 PC123`, capture depth 0 / slot 8
(`CaptureCellError(3) > CaptureError(1) > ScopeError(3)`), unchanged.

The original discriminant is `v26` from op7 PC14 (`message.type`). Tests
op10/13/16/19 compare that same value strictly against the four case strings;
branches op11/14/17/20 take matching edges e0/e2/e4/e6. The send case is B21:
e31 enters B23 directly and e32 enters B22, whose e33 enters B23 after the send.
B23 PC297 contains the actual close-case reads/call. It now has exactly one
case owner; e31/e33 are explicit fall-through ports, not copied effects.

## Resolving the selector of a comparison chain

Each proved miss link stores which canonical SSA operands are shared
with its immediate successor. Intersect that first mask with the
operands observed by successive tests along the dominated miss links.
If both identities survive, preserve the first operand preference.
Literal equality or equal printed names confer no identity.

Pairwise sharing is not transitive. In the chain `x === 1`, `x === y`,
`y === 2`, `y === 3`, the second comparison belongs to the first
dispatch. Cut the discovery link where the mask becomes empty and
start a new candidate at the first unconsumed comparison if it has
its own proved successor. Never split a comparison or edit a CFG edge.
A side entry into the first action can now reject the prefix while
leaving the second dispatch available. A successful enclosing region
retains ownership of any suffix it already claimed.

Miss edges dominate their successors through straight corridors, so
the runs are disjoint. Partition the sparse links once before ordering
roots by dominance. Both value-join discovery and clause construction
consume those same links without repeating selector resolution.

Every clause keeps its original comparison, operand order, evaluation
point, match and miss programs. A selector on the right still requires
predicate cases. Selection-use and pending-receiver checks apply to the
resolved selector before claiming the region. No comparison is folded
away, including repeated comparisons with reversed operands.

### Reuse across disputed value landings

Keep one match cursor per active dispatch. Initially only the first
match is known. Advance over the same physical destination or a
different destination whose private corridor ends at the same join
as the first. Once any destination differs, every later query must
name that first private endpoint. Leave the cursor before a failed
comparison so a query for the correct endpoint checks it again.
This bounds match inspections by the number of keys plus the number
of queries, without an additional table or speculative arm traversal.

The last miss, postdominance and the consumer of each Phi still depend
on the queried landing. Recheck those facts against the original graph.
The cursor belongs to the selector run and expires before the next
root. Neither candidate ownership nor layout changes its input links.

## Independent dispatch frontiers

A dispatch can own multiple shared continuations. The ordinary follow
is still the code after the entire region. Each additional landing owns
a separate body up to its next dominance frontier. Adjacent case entries
retain their original ordered fall-through proof.

* Try a closed comparison suffix first. A private join reached before any
  backedge can stay in the default body when the preceding cases have
  already proved one or more continuations. Moving the first landing
  into the frontier queue preserves this evidence. Neither a queued
  landing nor a join reachable around the suffix header is private.
  Retain the incoming miss program.
* Otherwise collect distinct non-dominated successors of case bodies.
  Use the loop forest's forward order to process a landing only after
  every possible predecessor. A landing can itself expose further joins.
  Reuse a stamped work queue and inverse ranks across dispatches. Single
  follow regions need neither allocation. A real outer follow stays fixed.
  Without one, the final outstanding landing becomes the continuation.
* Each shared body has one owner and one lexical placement. A case can
  enter the first body by ordinary switch break. A later target bypasses
  earlier bodies by breaking out of the corresponding enclosing block.
  For unkeyed independent landings, reuse the drained frontier to
  count case transfers. Promote a landing only for a strict reduction
  in labelled transfers, with no incoming tail edge and no loss of an
  existing implicit tail continuation. Preserve all comparison and
  case orders, the outer follow, and the relative order of other tails.
  Adjacent bodies can continue naturally. A direct miss that must bypass
  shared bodies owns an explicit default transfer and its edge copies.
  Preserve all original tests and their order. No path duplicates a body,
  replays a selector or introduces a state variable.
* TreeFlow checks the wrapper nesting, source edge, exact jump destination,
  implicit successor, miss and body ownership. Cell lifetime planning sees
  the same nesting. The discriminant prelude stays outside the wrappers.
  The normal control verifier rederives the projection on the original CFG.
* A branch bypassing the entire dispatch can share its real immediate
  postdominator. Keep that join in enclosing control only when it is
  forward, in the same activation, and reached before any backedge.
  The enclosing projection sees the same continuation for every dispatch
  outcome, including an explicit default transfer past multiple tails.
  Its synthetic arcs carry no runtime edge copies. Original case and miss
  edges retain their programs, and internal tails still require dispatch
  dominance. A diagnostic conflict cannot move a proved join,
  whether inside the dispatch's dominance domain or outside it.
  When abrupt completions leave only a virtual postdominator, the
  final miss can independently identify this boundary. Only private
  inert jumps belong to dispatch. Query the existing straight-line
  corridor index at the remaining miss entry. Its first boundary must
  have multiple physical arrivals, the same activation and incomparable
  dominator positions for dispatch and destination. Calls, writes and
  edge copies before the boundary remain in the default, even when an
  enclosing branch also reaches the boundary. If the miss edge owns
  a conditional default, follow the postdominator parent chain through
  joins dominated by the default entry. Stop at the first non-private
  node. Require convergence before any backedge. This handles a series
  of diamonds without expanding paths or copying branch conditions.
  Never cross a second external entry to infer a later exit. The normal
  ownership walk must still close every internal join, including
  independent return groups, before publishing the layout. A miss
  past these groups keeps its own transfer and edge copies.
  A forward diagnostic stop outside the dominance domain in the same
  loop scope can supply a missing boundary only after the physical
  query fails. A later stop cannot override the first proved landing.
  Alone it does not justify lifting internal actions. Encountering any interior conflict
  first must preserve the same layout when the miss proves the stop.
* External entries into case or tail interiors, incompatible activation
  boundaries and unproved
  fall-through orders still prevent recovery. A branch into the middle
  of a shared body cannot stand in for an edge to its entry.

### Loops inside a multi-join dispatch

A case or shared body can contain a natural loop. Check its header,
immediate parent and internal edges against the original body owner.
A case, a shared landing or the normal continuation can start at the
header of an immediate child loop. Keep the physical target for edge
programs and publish the dispatch scope as the lexical entry scope.
The loop planner then enters its existing wrapper and owns the header
inside that wrapper. Collect only these displaced entries, in header
order during the existing coverage check. Tree construction, cell
lifetime analysis and TreeFlow use the same sparse index. Verification
reconstructs the mapping and checks the header, parent and wrapper.
A loop interior or a skipped parent cannot serve as a child entry.
Checking the immediate parent at each header proves nesting without
walking ancestor chains.
An edge returning to an enclosing loop header that dominates the
dispatch stays with loop control. Discovery, tail ordering and port
construction use the same test for that edge. It never supplies a case
fall-through.

An ordinary loop exit may directly reach a verified case, tail or
continuation entry in the dispatch scope. The same landing check is
used during discovery, loop closure and lexical entry projection. Two
sibling loops can meet on one physical edge. The source loop must exit
before the destination wrapper starts. A transfer into the destination
interior or past an intermediate activation is not a sibling landing.

Keep explicit switch transfers at the original source. A silent fall-through must instead be reached **after** the
loop. Place its projected port in the dispatch scope so loop recovery
emits a break on the original edge, retaining that edge's copies. Check
the exact port ID and parent against the loop exit before verifying
the projected control graph. Missing or duplicate loop exits cannot
authorize an implicit transfer. A potentially spinning loop still
blocks private suffix folding even when its normal exit is adjacent.

For a final case whose loop exits to the normal follow, the end of
the switch can supply the continuation. Require no pending tails, no
miss transfer and no live phi at the follow. The loop break then
suffices without a labelled switch break. TreeFlow checks the actual
number of emitted clauses independently, since a miss-edge program can
materialize an extra default. An effectful default retains the switch
transfer that bypasses it.

When several physical edges leave the same outermost body loop for
the same adjacent entry, project one silent destination. Cache the
outermost loop along the parent path in the released layout workspace.
A destination is reusable only for the same body owner and exact
original target. Every original arc still has a distinct ID, source,
edge program and loop transfer. Only one representative edge names
the silent port. The verifier reconstructs the projection and checks
all source arcs, including the nonrepresentatives. Port compaction
updates later direct case, grouped case and miss references together.

A shared exit to the parent scope of the loop containing the dispatch
is a separate completion. It can be the immediate postdominator even
when normal paths take another iteration first. Do not claim it as a
switch follow or allow a conflict hint to reintroduce it. Retain the
original arcs from cases and shared bodies, including exits from inner
loops. Loop planning assigns the actual break owner. Verification checks
the enclosing header and exit against the original forest and projected
plan. Competing destinations, a direct case entry at that exit, or an
entry into the middle of another dispatch cannot use this proof.

Natural membership alone omits a case that always returns or throws.
For an unowned or parent-owned arm, check that every successor stays
in the same body or enters a later shared suffix at its exact entry.
All these bodies must be in the same natural scope, with no backedge
and only source returns or throws at the leaves. A shared suffix must
be dominated by the dispatch. The frontier processes these terminal
joins before normal landings, preserving dependency order within each
class. A terminal join never replaces the normal follow or the exit
of the enclosing loop. This local edge check covers diamonds
without enumerating paths. Only a closed arm inherits the dispatch
scope in the projection and its entry list. The original forest stays
unchanged. When these abrupt outcomes remove a common postdominator,
reserve an unaliased miss reached by pending tails as a possible normal
continuation before claiming a default body. Forward order, ownership
and selector-use checks still apply.

### Shared continuations with their own case keys

The same body may be selected by nonadjacent keys, or reached from a
nonadjacent case and from dispatch. Native fall-through would execute
intervening actions. Keep each test in place and lift the shared body
to the continuation list. The matching port retains its own edge program
even when two keys now break to the same destination. A case arriving
through a body edge still executes only that edge's program.

Key order only constrains comparison evaluation. A body may flow into
an earlier key without traversing a loop backedge. Index the start of
each body in the existing ownership log. Walk the dependency closure of
disputed entries using the drained frontier stack. A suspended body
retains its block and edge cursor. A finished body is shared by all
later arrivals. Reversing the finish order puts each lifted predecessor
before its successors, without constructing another CFG or changing
the comparison list.

When no existing tail enters a keyed body, stop at pre-existing tails
or the outer follow. Otherwise include the existing tails in the same
dependency walk, using IDs after the clause range. This handles chains
that alternate between unkeyed joins and keyed entries. A terminal
suffix must still prove its original scope and exact entry before the
walk. Keep all bodies in their original slots until the dependency
walk succeeds. Then reuse its empty stack for the old tail entries,
remap every owner and discard the candidate on a failed mixed layout.
An active dependency, cross-body backedge, incompatible activation,
or interior landing invalidates the proposal. Keep at
least one keyed action in the switch. Then recheck the remaining ordered
layout and every match and transfer port. The reverse-action fixture
covers dispatches at the beginning, middle and end of a chain, with
external entry tested separately.

A default with one incoming case can still be placed after that case.
When several cases or a shared tail enter it, include the default in
the same dependency walk. Remove its positional clause only after the
order is proved. A miss to the first tail falls through naturally and
retains any copies on the miss predicate. A miss to a later landing
executes an explicit default transfer with that edge's copies. Replay
the final miss against the original edge and exact landing in TreeFlow.

After default insertion and clause remapping, consecutive keys that
transfer directly to the same destination share one break. Each match
retains its own edge program on the predicate, including the final key.
Entering the shared break never executes another key's assignments.
An intervening action or default ends the group.

The last physical case may finish normally at the first shared tail
only if no synthetic miss clause follows. TreeFlow checks the source
block and the lexical successor separately from layout selection.
For an empty group its first key must select the same destination.
For the last clause the first tail itself must be the physical target.

Check entry dominance and ownership while indexing the clauses, before
walking any body. A late side entry then withdraws only the dispatch
corridor. Independent switches inside earlier arms remain eligible for
their own proofs, even when they have multiple shared continuations.

The block worklist doubles as an ownership log. Each clause traverses
only its own appended suffix. Withdrawal clears exactly the candidate's
claimed blocks and truncates its provisional clauses. The completed
root-discovery bitmap marks discarded interiors. Case identity uses
the unique physical dispatch root because a later candidate can reuse
the discarded region number.

An external arrival may first appear behind a private prefix of a later
action. At that point an earlier action can already contain a fully
visited independent dispatch. Keep an explicit distinction between a
published block owner and the visited mark of a withdrawn walk. Only
the latter may be reclaimed by an independent dispatch. A dominance
leaf always qualifies. A dominating dispatch can also precede several
independent dispatches in sequence.

For a withdrawn root with a real, directly dominated postdominator,
require that control reaches that follow before any backedge. The
candidate then excludes the entire follow subtree. In the sorted root
list check the first descendant, skip the excluded subtree by lower
bound and check the first remaining root. Both pieces of the interval
must be free of other dispatch roots. A virtual exit, inferred conflict
stop or external join cannot supply this exclusion. No additional
search is needed on ordinary unvisited roots.

These candidate interiors are disjoint. Each discarded body block can participate
in at most one such independent walk. Reuse no provisional clauses,
ports or ordering evidence from the rejected parent. Both the inner
dispatch and the surrounding ordinary control must still pass their
own checks before publication.

Full edge ownership, fall-through adjacency, projection and tree checks
still apply. A method with no surviving switch uses the existing fallback.

## Proof and source representation

`switch_region.{h,cc}` is entered only after the ordinary builder's duplicate
ownership census and epsilon forwarding both fail. Existing successful plans
are returned untouched. Case discovery uses canonical SSA identity, normal
and post-dominance, plus a shared edge-split dominator index: each later test
must be entered under the preceding miss edge, so consecutive independent
switches cannot accidentally become one chain. No PC or block-number ordering
is used. Default position follows actual fall-through constraints; only empty
adjacent labels may share one body's entry. Every original edge is retained in
the projection and rechecked against fresh graph-derived membership/ports.
A non-adjacent shared body remains a typed `kCrossEntry` refusal.

`SwitchStmt` owns its block and `SwitchCaseStmt` children. Each clause retains
its canonical original strict-comparison ExprId (including a Boolean complement
of strict inequality). `switch_syntax` independently proves that factoring the
repeated left operand is a read of one noncaptured private cache/parameter,
with at most its first initializing assignment and no test-side write. The
printer renders that first operand once in the header and each right operand
as its case selector. No expression identity is fabricated or borrowed from a
later case. Empty case labels have REQUIRED retention; recovery refuses a
projection that drops them. Case/test provenance uses the actual token stream;
counting and real sinks use the same actions and omission boundaries.

TreeFlow independently checks each case's test/body order, target, break and
fall-through original edge, and empty edge-copy programs. OriginalFlow retains
the original branch/operation identities. RecoveryFlow rebuilds lazy case
selection and case-body fall-through, using the original comparison ExprIds;
all normal/throw event correspondence is checked by the existing joint recovery
verifier on every print projection. Native breaks have explicit switch targets
and labels; loop continue retains its original LoopId/transfer proof. Nearest
breakable-statement tracking is separate from nearest-loop tracking, so a
loop break crossing a switch requires its original loop label. Cell
lifetimes traverse the same dispatch/case view through typed switch/case scopes,
never mapping unvisited original blocks to function scope.

The semantics reference is [ECMA-262 CaseBlockEvaluation and CaseClauseIsSelected](https://tc39.es/ecma262/multipage/ecmascript-language-statements-and-declarations.html#sec-runtime-semantics-caseblockevaluation): selectors are tested in order using strict equality; bodies after a match
fall through without further tests. Middle-default selection is distinct from
its body position. The pinned dynamic frontend corroborates the lowering in
`references/openharmony/arkcompiler/ets_frontend/es2panda/compiler/core/switchBuilder.cpp:43-66`
and `ir/statements/switchStatement.cpp:39-73`: discriminant save once, ordered
tests/default jump, then case bodies in order without invented breaks.

This remains a normal-control view. Branching case-expression regions, phased
exceptional control, captured/shared lexical scopes without a verified placement,
non-adjacent shared effects, nonempty unrepresented phi copies and unsupported
loop continuation corridors keep their typed refusals. In particular a for-loop
continue sharing an effectful increment epilogue needs a separate continuation
composition; the admitted loop fixture uses the verified direct loop-header
continue. No successful prior if-ladder is converted as a shortcut.

## Shared continuation in an enclosing branch

A native switch can complete at a forward join that also has incoming
edges from its enclosing conditional. Dominance identifies this shared
continuation in the same loop activation. The lexical control projection
provides paths from switch dispatch ports to the shared join. The common
control planner can then place the join in the surrounding scope, even
with several distinct incoming branches. The normal plan retains only
original edges and verification reconstructs the projection before checking
edge placement. Native switch emission, cell scopes and tree verification
use the same selected continuation. Actual case and fall-through edges
continue to own phi copies, control transfers and provenance. The projection
adds at most one arc per dispatch port and uses the existing dominator and
control checks.

`shared_follow_cli_test` compares the pinned O0 and O2 outputs with independent
Node oracles. Each configuration exercises nested `if`, strict multiway
selection, classic `for` with zero and repeated iterations, `continue` and
`break`, case test ordering and fall-through, selected join values, early
return and throw, ordinary and arrow closures, and suspended branches.
The shared switch fixtures exercise five and six incoming edges in the
official O2 disassembly. Mutation checks detect a duplicated tail and a
missing join value.

The `finallyJoin` and `finallyOverrides` fixtures also cover the pinned
compiler's two cleanup copies. The early-return copy is inside an original
protected range. If an inline cleanup or its overriding return throws,
original dispatch reaches a second copy. The test checks these traces
against the original O0/O2 protected ranges and compares the other traces
with the paired JavaScript. Both Node results and bytecode-derived completion
counts are reported.

The switch projection above covers normal control. An effectful switch
fall-through beneath `for…of` or `try/finally` still reaches the typed phased
ownership refusal in targeted O0/O2 probes. Closures created inside a
`for (let …)` loop can additionally require one cell allocation per
iteration. This probe reaches the separate environment renewal refusal.

## Verification

Scratch evidence is under `build/review/native-switch/`. Final reruns use the
`*-validated.log` / `validated-{previous,source}/` paths.

- Full build: `full-build-validated.log`.
- Source regression: **65/65** (`source-regression-validated.log`).
- New tests: **3/3** (`targeted-validated.log`). The fixture covers two/three-case
  fall-through, empty labels, default in the middle/at the end, a scoped let,
  nested-if break, return, loop continue, and lazy effectful case expressions.
- Node differential: **3,150 scenarios per contract** on real es2abc output;
  case/order mutations are observed. The target callback separately matches
  **260 paired-source scenarios**, including throwing getters/calls and a
  changing discriminant; inserting a break at the send-to-close fall-through
  is observed. Evaluation source never enters the decompiler.
- Control/TreeFlow mutation tests reject altered discriminant/ports, reordered
  cases, missing tests and a non-adjacent shared entry. Copy/register and split
  corridor variants pass. Both sequential depth and clause width are tested at
  200/201/400/800, with exact byte/work admission and one-less refusal. At 800
  sequential switches: control 14,871,421 bytes / 4,675,960 work; TreeFlow admits
  exactly 15,748,663 bytes / 2,141,730 work (its retained/check counter reports
  12,699,556 bytes). At width 800: control 5,987,628 bytes /
  1,907,264 work; TreeFlow admits exactly 6,368,444 bytes / 859,216 work.
  See `scale-validated.log` for all boundaries. The legacy work-only
  control verifier API does not return its transient memory peak, so TreeFlow's
  admitted byte boundary is measured independently rather than inferred from
  its retained-output counter.
- Sweep: **186/192 pass**, with only the six pre-existing failures:
  `family_source_cli_test`, `tree_structure_test`, `try_tree_test`,
  `class_tree_source_test`, `try_tree_source_test`,
  `file_generator_return_loop_source_test`. All six were rebuilt/reproduced
  against wtbase `f5c62475` (`baseline-failures.json`, individual logs).
- Cohorts: previous flags **538/620 -> 538/620**; source **593/620 -> 594/620**.
  Both 40-input runs have zero process failures, regressions, or changes to
  previously complete source bytes. Previous manifests are identical; the only
  source-contract manifest record that changes is o18/57687. Metadata-only
  records account for the helper scripts' 1007-row denominator.
- Peak RSS: four-worker child peak upper bounds 148,946,944 / 154,681,344 bytes
  (previous/source), plus parent peaks 18,644,992 / 18,677,760 bytes; below 1GB.
  `node --check` passes on the newly published record and fixture outputs.

An unrestricted TEST-ONLY probe was separately built in scratch; production
selection was not changed. An Acorn AST census of its verified complete output
finds **41 previously complete records / 68 native sites** under previous flags,
and **51 records / 89 sites** under source. Twenty other formerly complete
records hit typed native-projection gates in that counterfactual. None of these
conversions or diagnostic changes is present in production cohort output.

## Compiler round trip (not a byte-identical claim)

Fixture compiler identity/options/hashes are checked into
`tests/integration/fixtures/switch_fallthrough/compiler.json`.
`tests/tools/switch_roundtrip.mjs` preserves each original/emitted signature and
body verbatim and puts BOTH in the same per-method module/export wrapper. It
feeds `tests/tools/grouping_bytecode.py`; both sides receive the identical
identifier-valued string-export adaptation. No registers, branches, handlers,
operands or metadata are normalized. The grouping-only TOKEN comparison is
intentionally not an acceptance oracle for this structural recovery change.

All seven method pairs recompile/disassemble at default and O0. Strict assembly
comparison: **default 4 identical / 3 different; O0 0 identical / 7 different**.
There are no uncompiled/unverified pairs. Raw differences are retained in
`method-bytecode/*/{default,O0}.diff`, not relabelled passes:

| Method | Exact remaining difference and semantic explanation |
|---|---|
| `three`, `middle`, `empty` | Identical at default. O0 has an explicit jump to the immediately following switch-follow label for the final native break. No call, test or exit is removed. |
| `ordered` | Identical at default. O0 additionally initializes/saves the private discriminant cache, shifts private registers, and adds the last break's jump-to-follow. The ordered selector calls and strict tests, default/body order, receivers and exceptions are unchanged. |
| `dispatch` | Private cache initialization/register transport at O0; existing inverted-if syntax materializes a Boolean before its branch (also visible at default). This shifts labels and IC indices/SlotNumber. Each getter/call remains once, in the same branch/order, with the same receiver. |
| `exits` | Existing inverted-if Boolean materialization, consequent/else jump layout, and shifted IC slots/labels; the break and return destinations/payloads are unchanged. |
| `loop` | Private phi/cache declarations and register transports at O0, native continue/break jumps; the discarded postfix numeric increment becomes prefix increment (no retained old result), removing redundant ToNumeric transport and shifting IC slots. Its accumulator is initialized numeric and stays numeric. |

The source/engine Node differentials and fresh production OriginalFlow/recovery
correspondence verify these semantic claims; this report does not assert that
the differing assembly pairs are identical.

## Original and emitted target method

The original below is the evaluation-only callback with its parameter type
annotation erased. The emitted callback is the exact published method.

Original:

```js
function handleMessage(message) {
  switch (message.type) {
    case 'loadFile':
      if (message.fileUri) {
        loadFile(message.fileUri);
      }
      break;
    case 'connectServer':
      if (message.serverIp && message.serverPort && message.ca && message.cert && message.privateKey) {
        connectToServer(message.serverIp, message.serverPort, message.ca, message.cert, message.privateKey);
      }
      break;
    case 'sendMessage':
      if (message.message) {
        sendMessageToServer(message.message);
      }
    case 'closeServer':
      if (message.message) {
        closeServer();
      }
      break;
  }
}
```

Emitted:

```js
handleMessage = function(message) {
  let $value3;
  $loop0: switch ($value3 = message.type) {
    case "loadFile": {
      if (!message.fileUri) {
        break $loop0;
      } else {
        loadFile(message.fileUri);
        break $loop0;
      }
    }
    case "connectServer": {
      if (!(message.serverIp && message.serverPort && message.ca && message.cert)) {
        break $loop0;
      }
      if (!message.privateKey) {
        break $loop0;
      } else {
        connectToServer(message.serverIp, message.serverPort, message.ca, message.cert, message.privateKey);
        break $loop0;
      }
    }
    case "sendMessage": {
      if (!message.message) {
      } else {
        sendMessageToServer(message.message);
      }
    }
    case "closeServer": {
      if (!message.message) {
        break $loop0;
      } else {
        closeServer();
        break $loop0;
      }
    }
  }
};
```

## Multiple joins across loop boundaries

The number of joins is not a rejection criterion. Each original edge
retains its value transfers. A shared normal continuation, an ordered
case landing, an abrupt terminal and a transfer to an enclosing loop
have different ownership even when several of them leave a natural loop.

* Classify an indexed case landing before assuming an enclosing break.
  A returning arm has no path to the latch. It may still receive both
  a comparison edge and ordered fallthrough. Require terminal closure,
  dispatch dominance and a legal clause order before accepting it.
* After clause layout, use the original loop forest's order without
  backedges. A reverse pass proves that every successor of a candidate
  prefix stays in the same body and ultimately takes an explicit break
  port. Keep a normal loop continuation, preferring an immovable one.
  In forward order, a prefix may inherit a child loop only when all
  arrivals have that activation and the loop header has the same body.
  This admits diamonds without enumerating paths. A silent fallthrough
  cannot witness an abrupt exit.
* Only projected lexical owners change. Break slots, edge copies, loop
  targets and the physical graph remain intact. The verifier reconstructs
  the projection before checking the published control regions. A break
  across a nested loop still names the actual switch or tail wrapper.

The two passes reuse the block worklist, ownership stamps and state bytes
after layout selection. They take linear time and run only for a dispatch
with an owned child loop. No new adjacency or per-path storage is needed.

## Independent joins and external arrivals

Forest order schedules tails but cannot prove that independent destinations
reach each other. A normal miss can precede a shared return in that order.
If a landing sorts after the chosen follow, finish claiming the bodies.
Compare the exact incoming edge count of all non-root members with the
internal edges to those members. Every internal edge belongs to the incoming
set and each source is claimed once. Equality proves closure even with
parallel edges. An outside arrival, including re-entry through the follow,
rejects that candidate. Loop activation, clause order, terminal closure
and individual edge programs still require their own proofs.

The existing corridor census stores a full count instead of a saturated
byte. Only ambiguous candidates need the extra pass over their owned edges.

## Physical transfer identity in projected dispatch arms

Use the same binding-boundary predicate on both sides of the transfer.
A single executable jump may be followed by source positions for elided
expressions. Loop-owned positions, competing projections and executable
siblings cannot be consumed as boundaries. The original jump retains
its target and remains the only edge counted for that arm.

Fallthrough discovery replaces each validated key in its scratch slice
with the transfer ID. The enclosing test is available from the existing
lexical parent index. Relocated dispatch chains also stage transfer IDs.
Only a successful chain publishes its inline arm-to-jump links in the
existing continuation column. The printer uses that identity to emit the
transfer and elide every other position in source order. It never infers
the transfer from the last physical child.

### Positive dispatch and fallthrough landings

A labelled block of strict hits can own the first landing itself. Its
first key group exits that block, the next group exits the first action
region, and so on. The direct unmatched jump skips all actions. This is
the same landing sequence as a negative head guarding a miss ladder,
with one additional dispatch region and no additional action.

Use the existing ordered transfer census for both forms. Consume the
dispatch block only if every incoming reference is accounted for by the
contiguous first group. Check every enclosing action and the unmatched
edge before publishing any links. Never sort keys to reconcile crossed
landings. Binding-only positions keep their source boundaries. The
printer consumes the first group through the dispatch link, preserving
the original selector evaluation and subsequent key evaluations.

### Final landing and unmatched completion

Classify the unmatched path before collecting actions. A jump beyond
all actions contributes one edge to the outer exit. A jump to the last
key's landing contributes one additional incoming edge to that group.
The remaining references must match its contiguous keys exactly. Keep
the final comparison even if its key and the miss agree, since evaluating
that key can invoke a getter. A terminal unmatched path goes before the
keys as a terminating default so a falling-through action cannot enter it.

Each reduced region now links to its outgoing key group. If no preceding
action jumps past the final landing and the miss terminates or enters
that landing, the parent is a shared follow. Emit an empty final case
and leave the entire parent suffix untouched. Otherwise require the
enclosing action region and its full exit census. When a miss shares
that final action, emit its default label immediately after the final
key group, with a single copy of the action.

A grouped positive head uses its own continuation for the next key and
its elided consequent's slot for the terminal default. These links are
published together only after validation. No selector or action is
copied into a parallel tree.

### Native breaks across independent landing runs

Before assigning switch ports, contract consecutive tails connected by
an implicit transfer into an ordered run. Preserve the entire run when
choosing which target can use an unlabelled switch break. The existing
tail order is topological. The earliest tail predecessor of every member
must be inside the run or absent. An input to an interior member from
an earlier run forbids promotion, even when the head is independent.
A run flowing directly into the switch follow stays last.

Count original clause edges into run heads. Rotate only for a strictly
larger count, preserving the order within the run and among all other
tails. Remap physical block owners before constructing ports, so the
verifier still checks the original targets and edge programs. Ties,
protected final clauses and backward dependencies retain the existing
layout. This pass reuses the frontier buffer and takes linear time in
the owned blocks, outgoing edges and tails. It does not change the
dispatch, test order, record scheduling or cross-method state.

### Landing selection after keyed continuation lifting

Run the same placement proof on the final tail DAG after a successful
keyed lift, before assigning wrapper slots and physical port IDs. Count
a consecutive group of equal match destinations once, since it emits a
single transfer. Separated aliases retain separate transfers. Keep the
comparison sequence, edge identities and per-key copy programs intact.

A lifted default that already enters slot zero stays implicit. A later
default can contribute to the preferred landing if no live phi at its
entry requires a miss-edge program. Otherwise keep that target out of
slot zero so the copy stays in the explicit default. A rejected lift
does not publish any placement decision. Equal transfer counts retain
the topological order selected by the original lift.

# Forward control regions

Status: normal DAG and natural-loop forward fallbacks **enabled** after existing
structured, forwarding and switch recovery.

## Private branches with one shared continuation

Before building a statement tree, the normal layout checks whether the
ready queue would interleave the first fork with its sibling. With no
unrelated ready work, summarize each private subtree by
its first shared destination and the number of physical edges entering it.
At a vertex with multiple inputs the summary normally stops. When a
private prefix accounts for every incoming edge, compose the cached
summary of its join into the prefix and continue to the next cut. This
also handles successive private diamonds under either branch. The idle
target column records whether a fork has already been absorbed and whether
a path can terminate early. For a mixed prefix, the idle opening column
maps the fork to its join. Only during placement of an accepted enclosing
region does this reserve a slot below both arms on the local stack.
The last incoming edge still updates the physical entry census but does
not enqueue a second copy. Placement requires zero outstanding inputs.
This keeps pending returns and throws inside the prefix, including when
the last normal input arrives first. Both scratch entries are cleared at
placement, before any lexical labels are allocated. The reverse census must still prove
each local join and its exact interval independently. A return or
throw contributes zero normal edges and retains its payload. An unknown
sink, repeated target, pinned site, lexical store, incompatible completion
or different landing rejects the summary. For a shared destination both
arms must name it and account for every remaining incoming edge. An
earlier arrival is allowed only at that exclusive boundary. It may keep
an outer label if its source cannot join the decision. Interior summaries
always use the immutable indegree, even when only one input remains.
More than one landing edge proves a fork behind a linear evaluation prefix.

When unrelated work is ready, retain the existing straight or tree
terminal preference. If neither arm qualifies, a normal fork can still
close as a whole. Query the same memoized summary at the fork itself.
Zero remaining normal edges proves closure, whether each arm terminates
independently or both feed a shared suffix that eventually terminates.
Check every successive join against its original indegree. An external
input even at the final join prevents this proof. Reserve a mixed join
at the root just as for an interior fork, so a pending throw or return
stays ahead of the continuation. Resume the FIFO after the local stack
empties. The reverse census can publish successive decisions separately.

The independent verifier counts distinct interior children discovered
but not yet visited, excluding explicit landings. It saves this count
after consuming each local fork entry and before following its edges.
No interior edge can cross the landing, so the count at the landing
must match the saved count. A deficit means a pending outside edge
entered the interval below the fork. Unique child indegrees and multiple
landing inputs alone cannot exclude this case. Consecutive forks may
reuse a landing as the next entry without consuming a child twice.
This adds one integer per active local boundary and no extra CFG walk.

Outer joins can wait for inputs while an inner region is reduced. Their
number is irrelevant to the local proof. A pending vertex has at least
one predecessor outside the unplaced subtree, so its full indegree
cannot be supplied by a private interior. Only the exclusive landing
uses the remaining count. A path reaching a different pending vertex
exposes a second destination and prevents the contraction. This also
keeps an earlier physical edge into either arm visible.

If one physical edge directly enters an open cut, count that edge plus
the opposite arm's normal contribution. The arm must be private, and
it may either terminate on all paths or reach only that cut. Equality
with the remaining indegree lets the existing local stack drain the
arm before the landing, even when the direct edge makes it ready first.
This does not alter the original taken and fallthrough identities.

If the first arm owns a private join and all its paths then return or
throw, its normal edge count is zero. Keep that arm contiguous and use
the original opposite edge as the enclosing guard continuation. The
opposite entry must be unpinned and have exactly one incoming edge.
Its own layout is independent. Only the enclosing guard can reach it,
never a return or throw from the private region. This distinction
allows an open sibling without weakening the private entry proof.

For an accepted fork the existing local stack drains the private arms in
physical successor order up to the common landing. Even if the last normal
edge arrives early, the landing waits for pending abrupt leaves. An inner
guard can end before a sibling and still point directly at the enclosing
landing. Its slice records that destination without absorbing the intervening
ranks. Only a parent with the same continuation can combine those arms.
A standalone decision still requires an adjacent normal successor.
The reverse interval census still decides
which transfers can be removed, and the independent verifier still checks
every physical edge. Projections, activation groups, nested transfers and
deferred capture order retain their original scheduling.

The unplaced order suffix is the iterative traversal stack. Pending
indegrees retain the immutable entry census. Before interval construction,
the scope rows cache both successes and refusals per vertex. No extra
graph or per-vertex allocation is needed. Each private vertex examines at
most two children and is finalized once per summary.

## Problem and representation

A normal acyclic CFG may have a shared suffix that only some paths reach. An
ordinary two-arm region bounded by one postdominator can acquire that suffix
twice. An empty machine jump is not necessarily an epsilon source region: its
outgoing edge may own phi inputs. Shared suffixes can also contain calls or
returns. Neither duplicating effects nor dropping edge transfers is valid.

A labelled block ends immediately before a forward target. Each original node
is emitted once in topological order. A non-adjacent original edge first emits
its original value transfers and then breaks to that target's block boundary.
An adjacent edge retains its transfers but needs no break. Original terminal
completion must end the containing control region; it must never fall through
into the next node in the linear layout.

`ForwardLayout` owns node order, half-open scope intervals, node-indexed target
identities and order-indexed opening lists. `ForwardScopeId` is a typed identity.
The layout does not reinterpret operations, phi operands, exception routes or
lexical activation. It does not modify the ValueProgram or clone its edges.

## Algorithm and independent check

`BuildForwardLayout` accepts a single-entry DAG. A Kahn worklist establishes a
forward order without assuming arena numbering. For each non-adjacent target,
the earliest incoming source bounds its initial scope. Process scopes in target
order. A monotone stack keeps maximal disjoint intervals: overlapping earlier
intervals are popped and their starts extend the current scope. Retained output
intervals are then nested or disjoint. Each interval is pushed and popped once.
Opening lists place longer scopes outside shorter scopes sharing a start.

In phased control, a sibling waiting in the queue can end a label between
a deferred declaration and the reads in its branch. Ordinary and iterator
projections mark the live phase that owns a lexical store. Loop projection
preserves that bit. When a store has waiting siblings, remember the queue
tail and consume newly ready paths above it as a stack. Resume the earlier
queue in its original order when those paths and their linear successors run
out. A join with an outstanding predecessor cannot enter either ready set.
The split uses one index and the existing buffer. No second graph or solve
is needed. A store only suggests an order. Cell lifetime and tree checks
still have to prove initialization, visibility and capture identity.

Discovery uses O(V + E) work and O(V) auxiliary storage. Verification scans
coverage, reachability, original adjacency, forward ranks and scope openings/
closings independently; it does not repeat sorting or interval discovery.
Non-adjacent edges outside structured decisions must have an active lexical
target. Cycles and extra entry roots have typed refusals.

### Closed decision arms

The incoming-edge summary carries a decision bit through linear prefixes.
An empty normal frontier proves that all leaves return or throw, whether
or not the arm contains an internal join. With both entries private and
no competing ready path or partial join, keep the opposite edge pending
until the first decision arm drains. The ordinary reverse census still
checks edge ownership and chooses the published interval. No condition
is re-evaluated and each terminal retains its original payload. Straight
arms already follow their sole successor and need no special scheduling.

A shared cut with one incoming edge per arm can also hide a decision.
Use the decision bit from either arm, including behind a linear prefix.
The two summaries must name the same physical landing and account for
every outstanding entry there. Swapping the root edges changes which
arm is laid out first without changing the coverage requirement.

### Shared decisions in a single-entry projection

Two private arms that each contain a decision may drain together up to
their common normal continuation. Abrupt leaves contribute no normal
edges. The cut must account for the original incoming count in the
projection, even when an earlier arrival has already reduced the ready
counter. Ordinary layouts can still finish an open enclosing guard
using its remaining count. The projection also requires a linear-eligible
stop. Straight phase corridors and separate completion entries retain
their existing placement. The stop stays outside the two arms.

When a sibling is already queued, draining the entire fork requires
ownership through its final abrupt leaves. Both projected arm entries
must be private. Read the two decision bits from the completed cut proof
before consuming any of its scratch slots.

A fork with a single outstanding normal destination can still have
one independently closed decision arm. Both private entries and both
decision summaries must be present. Place only the arm contributing
zero normal edges next to the fork. Its sibling remains in the FIFO
behind earlier sources, including outside predecessors of the open
landing. Clear the local placement boundary as soon as the stack drains.
A rejected summary, cleanup barrier or two contributing arms cannot
authorize this partial placement. The reverse census still decides
which transfers can be retired.

### Independent regions with multiple internal landings

A fork may have two private arms whose internal joins cannot be described
by one normal destination. Before interleaving their ready queues, check
which arms are independently closed. This requires an idle queue and
the existing terminal-region eligibility checks. An earlier open join
must remain outside the nested body.

SplitArmIndex walks the existing adjacency on demand. In DFS preorder,
an arc to an unseen vertex extends the subtree. An arc escaping the
subtree must lead to an earlier rank. Propagate the minimum such rank
on frame return, with zero reserved for an unsafe site. Once escape is
excluded, summing original indegree minus outdegree over the subtree
counts incoming boundary edges exactly. Require one such edge and one
predecessor at the root. Equal counts alone cannot exclude an exchange
of edges between two arms. A previously visited component outside the
current DFS interval conservatively prevents closure.

Store ranks and closure answers in phase scratch. Each queried vertex
is discovered once, including in nested forks. The summary byte is zero
for an unproved region. With a private root and no escape, an excess
incoming count marks a suffix containing outside arrivals. Such a suffix
can be a continuation only when its sibling is independently closed
and an earlier join is open. Preserve all labels for the outside arrivals.
An exchange of edges across the arms fails the independent closure
check even when every individual indegree is unchanged.

A positive height in the same byte gives the height of the tree
of independent decisions, treating an unresolved crossing as a leaf.
This measures candidate nesting only. It cannot predict the final depth
of expressions or statements inside a crossing.

Compute the height when the DFS frame returns. A single independent
child passes its height to its parent. For two independent children,
reuse the terminal layout comparison with the smaller child nested.
Unequal heights keep the deeper suffix at the current level. Equal
heights preserve original edge order and add one level. Height h needs
at least 2^(h-1) disjoint leaves, so one byte suffices for this vertex
domain without a depth cutoff.

Suspend the continuing entry using the idle first-arrival slot of its
unique predecessor edge. Resume it only when the body exhausts its
ready work. Each arm retains its internal queue policy and all unresolved
transfers. The ordinary reverse interval census and independent verifier
still decide which labels and transfers are required. No synthetic join
is introduced.

### Split arms in projected components

A separate handler activation or a nested transfer elsewhere in the
view need not prevent isolation of independent decisions. At least one
arm must have a split frontier. Its sibling may also split or may close
through private joins. A straight corridor does not qualify. Require
an empty ready queue, no open join, two private entries and two complete
closure proofs. Normal ports, opaque leaves, loop transfers, close sites,
pinned vertices and nested anchors cannot establish closure. Both arms
must end in source returns or throws. A deferred capture demand blocks placement
at its declaration and every capture site, including inside either arm
or a preceding predicate. The ready walk checks unplaced endpoints and
counts the synthetic dependencies as incoming edges. The reverse census
checks the same endpoints before consuming each ownership slot. A scope
completed before the split leaves both closure proofs available.

Activation membership is an ordered path. Compare both header edges
and every internal edge, including arcs to already visited joins.
Crossing a boundary invalidates the source's proof without invalidating
the child's independent summary. An unrelated activation elsewhere in
the view does not affect the proof. The reverse census uses the same
comparison when adding a prefix or accepting a decision slice. The
existing activation queue remains authoritative outside the two arms.

The original incoming census counts nested arrivals. An external transfer
into either arm therefore invalidates its closure even if absent from
ordinary adjacency. The independent verifier checks every nested anchor
and target against the reconstructed guard owners. The enclosing label
and transfer source retain their identities across component permutations.
A speculative landing query cannot reserve a join on the nested transfer
stack.

### Closed arms containing internal labels

ForwardGuard records the rank of a fork and the first rank after its
closed arm. Only the direct skip edge loses its transfer and
label. The arm retains its own internal scopes, decisions and guards.
A guard boundary stops the ordinary decision-tree census. It cannot
be absorbed as a plain subtree with no internal labels.

The control builder attaches the first emitted body node (possibly a
scope wrapper) to the original branch slot. At the exclusive end it restores the
header as the sequence tail, so the other edge enters the next wrapper
or executable node. Both branch edge identities stay on the original
header for edge copies. Loop projection preserves the rank intervals.

A previously opened continuation can belong to the other arm. Require
both entries to be private and the continuing decision to supply exactly
the remaining incoming edges of the open destination. The split arm
still needs an independent closure proof. A side entry into any of its
sinks invalidates that proof even when the continuing arm is unchanged.
The earlier arrivals and their label remain outside the new guard.

The adjacent original successor determines whether the body runs on
the taken or fallthrough edge. Derive this from the verified ordering
instead of storing a second polarity bit. The verifier checks two
distinct destinations and rejects any exchange of the body and follow.

A direct skip can be the final incoming edge to a previously opened
destination. Record the first physical arrival before suspending this
ready destination. The reverse census extends the guard through a
private evaluation region only when both predicates skip to the same
destination. Start with the inner header's physical indegree. Each
preceding eligible vertex cancels its outgoing edges against arrivals
in the interval and adds its own indegree. A branch beyond the inner
header, a pinned site, a normal completion port or a protected operation
invalidates the prefix. The inner guard remains available independently.

With exactly one remaining input, the adjacent body edge of the outer
predicate accounts for the entire boundary. The prefix can therefore
contain private joins, linear statements and abrupt leaves. All their
operations and original edges stay inside the body. Sharing a continuation
does not authorize combining expressions. A parent and a child can
share an exclusive end even if an independent guard closes between
their headers. The independent owner census rejects side entries and
escapes. The plan verifier tracks active ends separately so a closed
sibling cannot supply a continuation.

Keep candidate headers on a stack in the reverse census. When both
edges of a new guard enter the older interval, subtract those two
arrivals before saving the older count. Its remaining excess over the
new count is constant while walking their common prefix. Store the
difference and the prior stack link in the unused slice of the guard.
An edge crossing a candidate header retires that candidate and restores
the enclosing count. A barrier discards the outstanding prefixes.
Each candidate is pushed once and retired at most once. No predecessor
list, path expansion or second graph traversal is needed.

Restore the outermost guard as sequence owner at the common end. If an
earlier unabsorbed edge still requires a label, closing that wrapper
provides the continuation instead. In either case inner predicates have
no explicit next node. The usual guard-chain emitter and tree-flow
verifier can now consider the operands subject to their existing effect,
edge-copy, scope, synthetic-node and receiver checks.

The independent verifier reconstructs innermost body owners during the
rank census, borrowing arena storage only for layouts with guards.
Only a header may enter its body, and every
other edge and label interval must stay within its owner. Every leaf
in the body must terminate abruptly. Check the plan against the exact
two entry points and original edge placements, including when an entry
is wrapped. The graph differential fixture reconstructs guard syntax
independently and compares node and edge traces under injected throws.

### Early exits inside an open region

A closed arm may rejoin internally and then return or throw. The other
arm can still reach a cut with a predecessor outside this decision.
Keep the closed arm contiguous before the continuing arm, including
when the normal contribution is the first physical edge. Original
incoming counts must account for the open cut. No outside edge is
consumed by the private join.

Two distinct physical landings invalidate a single-cut summary. Preserve
that reason in the existing summary bits instead of treating it like a
pinned vertex. A split frontier can remain as the entire continuation
while the opposite arm closes independently, regardless of edge polarity.
Both entries must be private. The closed arm must contain a decision and
end only in proved source returns or throws. It cannot borrow a landing
from the split arm. The split indication never grants ownership of a node.

A single-entry projection can use this proof as well. A straight
projected terminal, a close boundary or a synthetic completion cannot
serve as the closed decision. Multi-entry projections retain the original
component policy for a single closed arm opposite an open split. The verifier still checks the original arc directions,
local joins, outside inputs and the continuation at the split entry.

During the reverse census, a composed terminal arm has two possible
layouts. Retain the maximal interval for its enclosing decision and
save the rank of its private sibling in the unused target slot. The
forward sweep consumes that slot before assigning any scope for the
same vertex. An enclosing layout may claim both arms. Otherwise the
decision stops at the sibling entry and leaves the sibling's transfers
for its own region. The two choices share the same edge census, inner
join records and source terminals.

### Nested normal continuations

A forward decision can contain a fork whose two paths meet before the
outer join. For example, the inner test can skip an effect and resume at
a call that only the outer hit executes. The call belongs after the inner
test, inside the outer arm. Neither branch duplicates it.

The ready walk saves the earliest incoming source rank of each join in
the unused opening list storage. The reverse census can compose a private
arm with a continuation when all entries originate within the arm and the
continuation reaches the enclosing join. A linear evaluation prefix remains
before the fork. Pinned landings, outside predecessors, activation changes
and excluded evaluation sites retain the existing layout. The drained
ready array records the fork at the landing rank. Only selected intervals
publish sparse pairs of ranks in ForwardLayout, in increasing closing order.
These ranks are valid only for this projection and order. Loop translation
copies them with the order.

An arm can contain several consecutive forks. Each landing starts the
next slice, so the preceding decision closes before any test there. The
reverse census stages the pairs in the unused output vector and advances
by a full slice on every step. If an outside edge or barrier prevents the
chain from reaching the outer boundary, no staged pair is published.
A final return or throw also closes the arm. In that case the original
miss edge alone reaches the sibling. Continuation ownership does not
depend on the polarity of a test or the numbering of its vertices.

Both arms can have private joins. The first arm is bounded by the
sibling entry in layout order. If its final edge skips the sibling,
that edge identifies a possible normal continuation for the second
arm. The second arm can then consume a sequence of private slices up
to that continuation. The outer landing remains outside both arms.
A terminal completion retains its own vertex and supplies no new
normal destination. Both sets of local joins are staged together
until the exits agree. An incompatible exit or blocked interior
discards the candidate without changing the ready order, the
physical edges or the transfer census.

The verifier independently opens intervals in forward order. It checks
strict nesting, no earlier entry at the landing, at least two physical
incoming arcs and no escaping normal edge. The reverse builder installs
the continuation once as the fork's next node. The plan verifier checks
that identity, every physical edge placement and normal reachability
relative to the innermost active join. The execution oracle compares node
and edge traces including injected exceptions.

## Provenance, tradeoffs and maintenance

The use of block ends as forward branch targets follows established CFG
stackification. The reference inspected is LLVM's
[WebAssemblyCFGStackify, llvmorg-19.1.7](https://github.com/llvm/llvm-project/blob/llvmorg-19.1.7/llvm/lib/Target/WebAssembly/WebAssemblyCFGStackify.cpp),
licensed Apache-2.0 with LLVM exceptions. No LLVM code was copied and no LLVM
runtime or build dependency was added. Our closing-order interval closure and
verifier are independently implemented against the existing ControlGraphView.
The reference tag is pinned for provenance, not used as a package dependency.

A prototype placing all scopes at entry exceeded Node's parser stack at 800
independent regions. Interval closure reduces those regions to depth one. The
actual 11-node failing graph needs seven scopes and depth five. Structured
layout is not a promise of minimal nesting; inherently nested graphs still need
normal source/resource admission. Output formatting costs must include emitted
indentation rather than pretending arbitrary depth has constant output size.

Native tests cover the actual topology, 200/201/400/800 repeated regions, reversed
node IDs, 100 generated DAGs, exact/insufficient builder and verifier budgets,
cycles, extra entries and corrupt coverage/targets/opening chains. The Node
harness executes the **C++ layout**, comparing every original node/edge event
and injected abrupt completion with a direct graph interpreter. This is a
layout test, not ABC or full-source semantic acceptance.

## Control-plan construction and verification

`BuildForwardControl` adds typed `RegionControl` wrappers and `RegionTransfer`
ports without changing the original node/edge identities. An edge-origin port
exits a forward scope; a block-origin port exits the outer normal-completion
scope. Return/throw remain original abrupt terminals. Ordinary fallthrough,
branch arms and lexical scope closure jointly traverse the topological layout.
`VerifyForwardControl`, dispatched by `VerifyControlPlan`, checks that traversal
independently: each original node, wrapper and port is owned exactly once,
wrapper starts/ends match layout positions, and ports match the exact source
edge or terminal block. Both construction and verification use O(V+E) work and
storage charged to ControlQuota. Loop and exception projections are not accepted.

The native layout test also builds actual plans for all 111 graphs with abrupt,
normal and mixed terminals. For each plan, 64 deterministic branch assignments
compare original node/edge event sequences against direct CFG execution
(21,312 plan executions). Builder/verifier exact and insufficient budgets and
corrupt entry, target, source, continuation and edge ownership are checked.
These tests establish control-plan traversal, not emitted phi-copy semantics.

## Source-tree integration

Region wrappers emit BlockStmt with RegionOrigin (entry and optional target).
Edge exits emit BreakStmt with the exact EdgeOrigin; normal terminal exits use
BlockExitOrigin. Existing EmitBlock/Arm owns the edge assignments preceding the
break. AssignTreeLabels supplies labels from actual ancestry; brace planning
retains these scope boundaries. TreeFlow independently matches wrapper origins,
block bodies, exit targets and exact source identities, and independently walks
through wrappers to check the function-body origin. Correspondence accounts for
these synthetic origins explicitly; they are never epsilon ControlForward ports.

A wrapper beginning at a basic block must not enclose that block's earlier
linear operations unnecessarily. In particular, an entry environment allocation
and its declarations can otherwise become invisible after an inner label ends.
The builder now emits the original linear prefix before wrappers beginning at
that block and the control transfer inside them. A per-block optional prefix
length prevents replay across nested wrappers with the same entry. This only
moves syntax across operation-free label entry; it crosses no original operation,
branch, edge transfer, exception handler or loop. It does not hoist conditional
initialization or replace environment allocation with source scope entry.

TreeFlow consumes that original prefix independently before checking wrapper
syntax, then checks the remaining operations and exact original edge copies.
Existing cell identity, initialization, capture and lifetime verification remains
active. Prefix classification uses typed ValueIR control transfers, not opcode
sequences, register layouts, sample names or a cell-operation admission list.
Each block prefix is scanned at most once per consumer; work is linear in original
operations plus control nodes, with one budgeted optional index per block.
This is not a general proof for relocating declarations across arbitrary regions;
other inaccessible lexical bindings must still fail the independent verifier.

`forward_tree_test` forces this plan on decoded v7 bytecode, with register-copy
and block-split variations, optional effects, phi-selected results and allocated
lexical cells read beyond a label boundary. It checks
fresh semantics, bad break targets/origins and reordered phi assignment/break.
The Node oracle executes printed source with normal and throwing dependencies;
removing the break must change observations. This is source-level acceptance of
these fixtures, not general Ark execution.

The eight optional-tail O0 cases now reach a guarded-member call print refusal:
flat labelled control does not let the current optional-call projection combine
the retained function reference with its receiver. Relaxing that refusal would
permit repeated property reads or an incorrect receiver. Their fixture manifest
now records the exact print cause/method/site instead of the historical ownership
failure. Tests require that refusal with no source or successful output passing
the same runtime oracle; they do not count these inputs as recovered.

## Remaining integration

- Natural-loop integration is accepted below. Extend phased-exception regions
  only with distinct verified identities; their existing typed refusals remain.
- Broaden decoded/source tests to shared-effect suffixes and retain exact phi
  transfer boundaries, including edges sharing targets or operands.
- Resolve guarded-member projection and the separately diagnosed remaining
  structure/decision refusals without cloning effects or re-reading callees.
- Retain terminal completion and lexical binding activation; never make a try
  exit, loop transfer or return into an ordinary fallthrough.
- Keep O0 source/ABC, fixed/source and whole-input zero-regression/RSS acceptance
  for further recovery changes; current remaining refusals are not completion.

## Loop projections

The next implementation must compose forward regions inside the existing
loop projection, retaining separate projection and original CFG identities.
The current integration boundaries are concrete:

- `LoopControlBuilder` currently assigns synthetic loop units across the entire
  skeleton node array and publishes original arcs as a prefix. Added region
  nodes must not index its old synthetic array or masquerade as original blocks.
- `ControlLoop::body`, top-level entry and each scoped root need their own
  region entry. A single global outer label cannot join distinct loop bodies.
- `VerifyForwardControl` currently rejects loops; `ControlCheck` understands
  loop wrappers/transfers but not region wrappers/transfers. Verification must
  prove both lexical label targets and the original loop transfer ownership.
- `RegionOrigin`/`RegionTransferSource`, source emission and TreeFlow currently
  use original block/edge identities. Projected links are not implicitly real
  EdgeIds. Original phi copies must execute exactly once before region breaks;
  loop transfer units keep their explicit break/continue owner.
- Lexical declaration prefixes may precede labels only within their original
  activation scope. Loop entry, condition/latch effects, return/throw and
  exception routing cannot become ordinary fallthrough.

Use a single bounded component census and compact per-component adjacency;
repeated full-graph allocations/scans for every loop would be quadratic.
Acceptance still requires decoded loop/phi/capture/exception adversaries,
register/copy/block variations,200/201 and geometric scaling, independent source
flow checking, and whole-input zero-regression/RSS validation. No recovery
increase is claimed by this diagnostic result.

### Shared multi-entry layout implementation

`BuildForwardForestLayout` now lays out a disjoint acyclic entry forest directly
in borrowed projection IDs. `ForwardComponent` records each entry and its
contiguous interval in one global order. A single adjacency census initializes
indegrees; a component-draining Kahn queue assigns/checks root identity on every
arc. A target reached from another root is rejected, not silently reassigned.
The existing monotone interval closure then creates lexical scopes without
per-root graph copies, rescans or node renumbering. Work is O(V+E+R), auxiliary
storage O(V+R), where R is the entry count. This retains the existing algorithm's
provenance and licensing; no new dependency is introduced.

The single-entry API wraps this shared implementation. The independent verifier
checks complete contiguous component intervals, root identity, reachability,
original adjacency and forward ranks, and forbids both edges and label scopes
from crossing a component boundary. It does not rerun Kahn or trust builder root
assignments. Disjoint roots are this adapter's representational prerequisite;
merged-entry graphs need an explicit shared ownership model, not a new sample
pattern or a claim that such graphs are invalid language constructs.

Native tests cover1/200/201/400/800 components, reversed physical node IDs,
exact construction/verification work and memory limits, duplicate roots, cycles,
shared suffixes across roots, mutated component boundaries and label targets.

### Projected forward control plans

`BuildForwardControlView` now consumes the shared forest layout and creates one
outer region/entry per component. All original view vertices and arcs retain
their IDs; generated region wrappers and transfer ports follow the original
vertex prefix. `ControlPlan::view` preserves the borrowed identity domain. A
projection owner must map its synthetic units and links before publishing a
normal source plan; this API does not turn projected links into ABC edges.
The existing normal single-entry builder and verifier wrap this common path.

`VerifyForwardControlView` independently checks component boundaries, each outer
entry, wrapper/port ownership, exact arc-source identity, branch placement and
terminal behavior. A normal terminal leaves only its own component's outer
region; return/throw remains abrupt. The verifier does not invoke the builder.
Storage and work remain linear in vertices, arcs, components and generated
regions/ports; per-entry full-graph copying and discovery are absent.

The native forest regression now interprets all component plans and compares
visited original vertices/arcs with direct CFG execution,64 branch schedules per
entry, for1/200/201/400/800 components in both physical numbering orders. It
mixes normal, return and throw sinks; mutates roots, port targets, anchor blocks
and view identity; and checks exact build/verify budgets. Native layout/tree and
Node source regressions pass4/4 in1.20 seconds (`forest-control-final.log`).

Next, the loop owner must install original loop wrapper/transfer identities,
map synthetic continuation arcs explicitly, choose each loop's new body entry,
and supply an independent original-CFG/loop check before source publication.
At that prerequisite checkpoint, `LoopControlBuilder` had not enabled the
fallback. The loop/source integration and acceptance below supersede that gap.

### Loop identity adapter (current integration)

After the existing structured/forwarding/switch attempts refuse a normal graph,
the forward fallback can now recover its natural-loop projection. Loop discovery
and exit-corridor ownership remain the existing common analyses. Each original
loop body enters its own outer forward region; original blocks/arcs remain the
prefix, and additional label nodes do not index the loop synthetic-unit array.
Published loop headers, parents, wrappers, bodies and exits retain explicit
identities. This path is currently for normal ValueIR; phased exception views
retain their existing adapters and typed refusals.

A forward break records either an original edge, an original normal block exit,
or a typed LoopId for a nested loop wrapper's continuation. The last alternative
must never be exposed as an ABC EdgeId. Source emission and TreeFlow retain the
corresponding LoopOrigin and emit no duplicate phi copies. Projected wrappers
without a continuation use exitless termination; they cannot invent a normal
completion. Region anchors/targets are mapped for provenance, while an optional
prefix identifies only an original executable block. A label before a loop
wrapper cannot hoist the loop header's declarations outside its activation.

Verification derives a fresh loop forest/projection from immutable original CFG,
checks every published loop identity, then reconstructs a bounded projected
shadow. It validates anchor, target, prefix, original/synthetic transfer identity
before restoring the borrowed view. The independent forward-plan verifier checks
all projected arcs, unique ownership and lexical target boundaries; it does not
run the layout builder. Mapping and shadow checks add linear work/storage;
existing loop discovery and indexed ancestor/exit-corridor costs are unchanged.
All temporary shadow vectors and metadata are charged before allocation.

Native cases cover sequential/nested/no-normal-exit loops, wrong loop bodies,
wrapper anchors, original edge owners, nested-loop continuation identities and
prefix hoisting. Construction and verification exact budgets and1/200/201/400/800
scaling are checked. Decoded source tests force the new plan through register
copies, split blocks, phi results and lexical cells; Node tests observe zero/many
iterations, condition/call throws (including undefined), effect order and result
identity, and detect deletion of a required break. This is not Ark/device proof.

### Independent decisions in normal loop projections

A normal loop projection keeps original block IDs and adds separate
activation entries. Compute dominance from the existing virtual root over
all entries. Compute postdominance over the same physical edges, excluding
virtual entry arcs. A second activation outside a closed interval does not
invalidate the interval. An independent entry inside the body or at its
exclusive join defeats the required mutual dominance relation.

For a statement region, check original definition, commit and edge-qualified
Phi uses even when the projected component ends at a terminal and contains
no live Phi. The first eligible proposal builds the declaration-cut index
once in the phase arena. Protected completions and lexical endpoints remain
in their own activations. A rejected proposal leaves disjoint candidates
available. Nested transfers, ordered groups and capture-constrained plans
retain their existing narrower selection policy.

The projected skeleton owns structural decisions. Its certificate retains
original block identities and every component entry. Verification rebuilds
the outer edge census and checks each local skeleton independently. The
same component can appear at a different position in the entry list without
changing the ownership of its statements.

### Selection results and declaration cuts

For a live operand Phi input, distinguish the read of its source from
the edge write at its destination. The original definition, commit and
read links retain the full lexical cut checks. On the write link only,
stop walking outward when the current region owns this exact exclusive
join. This leaves any crossed inner regions cut. The reverse link from
the join and every subsequent use remain independent checks.

In a loop projection the incoming edge must retain its original index,
source, target, kind and successor ordinal. Entry inputs, protocol reads
and redirected transfers have no exemption. No Phi is removed or
relocated. Local verification still accounts for the original edge
program and the enclosing layout still owns the continuation.

### A decision following a projected join

In a forest with multiple activation entries, a branch can have one
straight arm and one arm with private decisions. Keep the next decision
outside the branch when both arm summaries identify that same landing,
their normal edges exhaust its original incoming count and no earlier
arrival has consumed an edge. The landing must itself be a real eligible
decision. An implicit terminal port or a straight path to such a port
retains its previous placement.

The existing ready walk keeps the proved arms contiguous and releases
the landing only after the actual arrivals. This does not cross a pinned
site, capture order, nested transfer or protocol group. An unrelated
outstanding join cannot supply any of the required arrivals. The reverse
interval census and independent edge verifier still check the result.

### A live selection with private abrupt completions

A selection can write a live Phi on every continuing path and still
have an early return or throw. The physical postdominator of its header
can then be virtual. Keep every prior strict SESE choice. Only examine
unresolved value joins of a normal method or its normal loop projection
when the existing scope and transfer rules permit a region.

For a join J with immediate dominator H, use the dominance subtree of H
minus the complete subtree of J. The exclusion removes one child. A
reverse preorder sweep folds each child summary into its parent, delaying
the current best J until H has been checked. The extrema of all outgoing destination
positions must lie inside H's subtree. No arc from the interval can enter
a strict descendant of J without contradicting dominance. Thus all
normal exits must enter J itself. On the acyclic view, the sum of
outdegree minus indegree over the interval plus the original indegree of
H must equal the original indegree of J. This excludes additional inputs,
including a continuation that reenters an apparent private return.
Parallel edges count separately. The sweep uses linear time and arena
space and never enumerates paths.

Require a real return or throw, at least two incoming join edges, and
the existing declaration, projected edge and scope checks. Reject
competing open joins, protected completions and silent terminal ports.
Keep the physical terminal in the local projection. Only the normal
continuation becomes an outer successor. Local skeleton construction
must select that exact continuation. Verification replays the original
edge census, completion boundaries, local skeleton and translated plan.

Statement continuations use the same proof even when no Phi is live.
Borrow the inverse CSR offsets from boundary construction before releasing
them. Count physical arrivals separately from synthetic entry arcs, and
only apply the census in projections without transfer replacements.
A real postdominator keeps its established region. With a virtual exit,
leave terminal-only joins to shared terminal recovery. Compare children
only after their subtrees are complete. On the acyclic projection every
incoming edge of a direct child subtree enters at its root. Adding that
indegree to the subtree balance therefore counts outgoing edges. A child
with any such edges all staying under H would reenter the proposed
interval. Merge it immediately instead of treating it as a competing
continuation.

A child containing a blocked terminal, a protected site or an edge
outside H must itself be excluded for the interval to be legal. Give it precedence and still
check the residual interval and its exact edge balance. Otherwise prefer
a live value join over a statement continuation. When a stronger child
replaces a provisional one, merge the displaced subtree exactly once.
Equal priority alternatives at one header inhibit that choice only.
Enclosing headers still receive the
complete subtree summary and independent siblings remain eligible.
A statement region cannot absorb an interior live selection.

Read scope endpoints and projected protection marks before their
conversion to prefix counts. They propagate as physical subtree facts,
including through a rejected nested proposal. Only the exclusive
continuation can keep those sites outside the proposed interval. If
two distinct children require exclusion, or the header itself is
protected, keep the original boundaries. Selection does not authorize
movement. The subsequent interval check still uses the completed prefix
counts and the local projection still checks completion semantics.

### Common dominance interval

ControlRegionInterval borrows the preorder coordinates of the header
and its direct child follow from one dominator tree. The two retained
ranges drive declaration cut membership, prefix sums for proposal
selection and retry, and copying the chosen members. The same ranges
distinguish nested switch roots from sequential dispatches during
rollback. Coordinates are local to the originating graph view. The
interval neither proves closure nor permits mixing projection IDs.
Physical edge checks and the independent skeleton verifier remain in
charge of accepting each candidate.

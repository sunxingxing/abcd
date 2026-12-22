# Shared abrupt tails and control ownership

## Predicate dependencies during layout changes

The initial downstream-first reduction links the queries whose inputs may
change on a later lexical proposal. The link occupies the space recovered
from the optional predicate ID. It is independent of the regional lookup
queue, which can be active while the retry list is being traversed.
Both lists are scoped to one graph view.

A missing follow predicate is stable only when its lookup ancestry is
immutable. A closed prefix remains sensitive to refinement mode. A linear
prefix leading to a single physical sink has no mutable follow rows in its
suffix. The prefix reaches the same predicate on every path. A user stays
in the list if its nested reduction can change, or if the selected join
requires a task-specific proof. This retains transitive dependencies without
a second reverse graph. During retry, changed ancestry and changed child
decisions select the reductions to recompute. An identical reduction stops
further propagation. Layout claims are checked separately from predicate
identity.

## Lexical ownership at a disputed cut

A reaching proposal changes placement before its continuation. A reachable
capture or declaration blocks the proposal unless the continuation dominates
both endpoints of every reachable pair. This includes pairs with only one
endpoint visible from the header. A bypass, a sibling or a separate entry
cannot lend its declaration to the new prefix.

For one pair the existing dominance index answers the query directly.
For multiple pairs the first disputed scoped cut builds a method-local
summary. Seed both endpoints with their nearest common dominator and merge
over physical successors in reverse topological order. The summary stays
valid across lexical retries in that view. The continuation retains its own
scope planning. Independent entries contribute only where their paths intersect.

## Reusing an ordered prefix of disputed continuations

StructuralRecovery owns one ReachingProposals instance for the duration of
conflict resolution. Its analysis domain fixes graph identity, revisions,
entries, indegrees and dominance. Its immutable RegionTree supplies the
same closed suffixes and SESE cuts across lexical preferences. A repeated
header and continuation can reuse the first physical proof or its refusal.
A different pair starts with no committed roles. An invalid domain cannot
serve a hit.

Layout failure is never memoized. Each retry rechecks the current task
stops, scope, predicate decisions and physical ownership. Only the initial
affected list is visible when placement resumes. Suspend every later
extension, including its guard roles, before reporting that list.

Each subsequent conflict must match both the next physical header and
its continuation in the previous sequence. The resolver appends a header
after all its guards. During suspension its inactive DFS minimum stores
that final position and two spare bits per row retain the original role.
Reactivation restores only that slice and schedules its affected sites
normally. A partial retry can restart without exposing the unused tail.
At the first mismatch truncate the suspended suffix before a fresh walk
can overwrite any slot. No path, expression, or lexical layout is cached.

The last refused physical extension belongs to the end of this exact
sequence. A matching pair can reuse that refusal only after replaying
every accepted cut in order. Replacing the seed, truncating the prefix
or accepting a new extension clears it. The refusal stores just the two
node IDs and never publishes speculative guards. The same pair under a
shorter prefix must be proved again, even if it ultimately fails too.

Index contributions in commit order. The first contribution to reach a
dominator marks it as initial or extended. A retry clears only indexed
extension paths, stopping at an initial mark or a previously cleared
ancestor. The retained prefix stays indexed. Changing the physical cut
clears both classes before the next query.

### Restart after withdrawing a proposal

A failed layout can leave just a prefix of the ownership chain. When a
combined preference or a new direct follow changes only queued work,
the task stack tip from the rejected suffix is no longer trustworthy.
Rewind to the last surviving cursor and replay that cursor with its saved
task extent and pending link. Interior predicate operands have no cursor,
so the rewind includes their decision head. With no surviving cursor,
start from the projection entries. For an indirect guard that can affect
a different decision head, retain the full restart when there is no known
affected owner. The verifier still visits the entire selected graph.

## Normal completions after relocation

The recovery projection owns the selected layout for one verified tree.
A relocated suffix can end in an explicit jump or in a synthetic edge
created when the suffix moved. Both query the same normal successor
index. The physical parent alone cannot establish that successor.

A terminal guard can own a return, throw or a retained loop continuation.
Its miss path then ends after the guard's original suffix. A lifted
decision may rejoin that path when its enclosing guard and the jump
destination have the same representative. The lifted arm must contain
only a transfer to one complete conditional with no prefix, trailing
effect or synthetic join. Binding and cleanup checks still apply.
A projected declaration inside a terminal suffix requires a private
temporary with closed storage. Its initializer must be its first use
without a read or capture at entry. Its last use must belong to that
same straight statement list. A competing projection, loop owner,
escaping read or uncertain binding retains the original layout.
The plan records the predicate polarity and the printer emits the
selected arm and decision through their existing source boundaries.

Restoring the alternative links the former abrupt arm to the common
successor. Queries follow and compress these links in the existing
scratch columns. A cycle or an intervening effect prevents the fold.
This index expires with the projection. It provides no proof for a
different binding plan or CFG revision.

## One regional proof per physical control site

StructuralRecovery owns a 16-byte row per vertex in its phase arena.
It replaces the separate 12-byte predicate slot and 4-byte enclosing
region index. The row belongs to one control view, CFG revision and
entry set. It cannot be reused by another projection of the same
method. Predicate prefix consumption updates the query slot only.
The enclosing header, real boundary proof and prefix placement remain
stable as lexical follows and tentative layout claims change.

In the acyclic view, a binary header opens a nonempty bounded region
when its targets differ, its immediate postdominator is real and the
header immediately dominates that stop. An outside entry to a target
before the stop could reach the stop without passing through the
header, contradicting dominance. The direct header edge makes the
header the immediate dominator of each such target. Equal targets
have no interior. Virtual stops and multi-exit proposals stay separate.

The postdominator sweep records this proof while both targets are
available. Topological order establishes membership, and the terminal
sweep checks every physical crossing. An unproved crossing disables
the shortcut. Both follow planning and prefix selection then read the
same boundary without fetching the header and its arcs again.
Topology-only walks use the original successor range. Completion
analysis still reads the full operation and projection metadata.
The independent verifier continues to check physical ownership.

## Composing a prefix proof

A predicate query keeps its physical evaluation arc and opposite
target for one immutable control view. A new lexical proposal can
change the ending predicate and its declaration requirements. It
cannot change those two physical inputs. The regional worklist clears
only the former when looking up a new match.

The reverse reduction checks that the evaluation entry has one incoming
edge and the ending test has two distinct destinations, one of them the
shared arm. A leaf records the other destination as the fallback. A
parent inherits the child's proof and join only when the child evaluates
that other edge with the matching polarity. Otherwise the old physical
walk can still locate the first inconsistent predicate for diagnostics.
The proof bit is part of the reduction's equality check. Its loss marks
the claim dirty even if the lexical join does not move.

During a retry the task stop and shared-arm ancestry still invalidate
existing layout claims independently of predicate reduction. When
the mode and prefix are stable, an unchanged certified nested decision
already supplies the join. A leaf depends instead on the ancestries of
the shared target and fallback. An unchanged follow tree with no mode
transition or pending queries requires no predicate pass. The initial
discovery and the independent verification are never skipped.

This certificate answers only the structural prefix question. Checking
the proposed cut still requires the current control domain, dominance,
normal completion and declaration rules. The independent verifier
checks the original arcs, evaluation prefixes and owner scopes. The
certificate never authorizes moving or replaying an expression.

## A merge can also be a predicate

Before tree construction, reaching conditions distinguish the edges
entering a test from those entering its arms. A diamond may converge
on a test with several predecessors. The enclosing region must account
for every incoming edge and reject additional entries. The test can
then use the enclosing stop when both arms reach it, an abrupt bypass
exists, and at least one arm has no other entry before the stop. This
proof applies only at that stop and cannot replace a nearer join.
The merged test remains a single evaluation. Its multiple predecessors
still prevent it from serving as a private arm of the earlier diamond.

The existing bottom-up traversal carries both facts. No new graph or
predecessor walk is required. The independent small-graph oracle counts
external edges into each arm, including edges from the opposite arm.
The fixture mirrors both diamonds and distinguishes a shared prefix
before the stop from a shared predicate at the start.

## Consuming the chosen edge after projection

The control plan owns the original decision and both physical edges.
A later statement projection can prove one edge empty after binding,
nullish or loop recovery. The remaining action is a body and its
original polarity. A missing alternate, an omitted alternate and an
omitted consequent use the same representation. Two executable arms
have no such projection.

Predicate reduction, suffix alternatives, nested choices and iteration
completion use this shared answer. A staged choice saves the edge
direction before any terminal leaves change their print layout. A
terminal subtree that exits to the label on some paths and transfers
elsewhere on every other path cannot run the suffix. Its opposite edge
can therefore own the suffix, including when the original true edge
was empty. Only the final proposal may consume an omitted arm, after
switch discovery. The existing checks on moved declarations, joined
predicates and the count of physical jumps still apply. Refusal leaves
the earlier choice unchanged. This is a projection of existing facts,
not another condition walk or a printer-side control-flow decision.

When a final split closes an arm, preceding choices in that arm may
also target the same continuation. The pending terminal IDs form a
second worklist alongside the pending choices. Each final split owns
its containing list and each abrupt leaf owns its prefix. A nested
split processes its own list. The enclosing choice still owns the
outer fallback. A prefix miss retains the terminal decision or abrupt
transfer in place, except for a break already proved redundant at the
end of the arm. This preserves the order of prefix effects and keeps
the fallback out of paths that bypassed it. Both worklists stop as
soon as the owner has accounted for every transfer. They publish no
partial edits on a failed scope or coverage check.

### Keeping the previous layout until all transfers are known

An empty alternate can be useful in a flat else-if chain. Eagerly
dropping it increased nesting in 63 functions in the paired corpus.
The alternative planner now queries the same empty-arm proof locally
and retains the old orientation until it can remove the owner label.
Failure leaves the chain untouched.

A restored return, throw or iteration transfer keeps its own target and
payload. The joint completion check recognizes that it bypasses the
current suffix without charging the original break to a second owner.
A loop exit that may reach the successor is excluded. For detached
lists, only the retained child can supply the enclosing choices. The
relocation must still lead from that child to the same owner, and its
suffix must be a direct executable return, throw or continue. A moved
normal expression, a separate continuation, a hidden transfer or a
different scope fails this proof. No statement crosses the relocation
site or a cleanup boundary.

## Closed terminal trees in forward layout

A method which still requires forward scopes can contain independent
terminal regions. At a binary branch with an unrelated ready sibling,
neither newly ready arm would otherwise be adjacent. Prefer an existing
straight return or throw. If neither qualifies, a closed terminal tree
can occupy the same slot. All entries in that tree must be physically
private. A remaining predecessor count of one is insufficient when an
earlier predecessor has already visited a join.

The forward planner queries the original control view before consuming
either edge. It uses the same linear-site and terminal predicates as
structural recovery. Nested exits, activation groups and explicit capture
constraints retain their own layout. An ordinary projected site can
participate, but a normal port, loop transfer, handler, lexical store or
iterator cleanup cannot serve as a terminal proof.

The interval buffer holds an iterative postorder stack before interval
construction. Unassigned positions cache both accepted and rejected
subtrees. Once selected, the first child follows directly and the other
uses the local stack. All edges still consume their original incoming
counts. The remaining ready queue retains its relative order. A binary
node in the selected tree needs just one nonadjacent transfer. Its entry
becomes adjacent and no successor escapes the tree. This affects block
layout within a method only. The independent forest verifier checks
physical targets and lexical ownership after layout.

## Direct control inside a forward forest

The edge census runs in reverse rank order. Its last label-start write
is the earliest source. Before the ready walk consumes incoming counts,
the idle interval stack retains the original counts. After the walk the
drained counters hold exclusive subtree ends. A return or throw closes
its own interval. A linear site inherits its only child's end. A decision
requires the first child immediately after the site and the second
immediately after the first closed subtree. Every child must have one
physical incoming edge. No interior edge can leave the region and no
outside jump can enter it. A shared root remains addressable.

The scope pass records maximal binary-rooted intervals in layout order.
Interior second-arm edges keep their original identities and consume no
label or transfer port. The enclosing sequence contains only the root.
Reverse preorder reduces child heights on an arena stack. The same
height comparison as normal structural recovery selects either two arms
or an abrupt guard and its original sibling as the lexical follow. Both
children terminate independently, so an outer follow cannot change the
height available inside either child.

Verification checks physical targets, unique interior entries, scope
boundaries, completion kinds and component containment independently of
the height choice. A forward tree must end at a scope closing or at the
end of its component. Each binary row must account for both original
successors, with at most one represented by the follow. The plan verifier
checks original edge owners and placements even when there is no port.
Loop projection replay preserves the same interval identities. The
execution oracle emits the selected guard directions and compares node,
edge and fault traces against the original graph.

## Lexical boundaries in a forward forest

The ready walk retains all capture and activation ordering constraints.
Each deferred capture adds a placement dependency to its declaration.
Cross-component dependencies are rejected during that walk. Once the
order is final, mark the declaration and each capture in the retired
component column. Each site consumes its marker before the reverse
census overwrites it with projected completion facts. No decision can
hide an endpoint. A decision may land at a capture because the landing
stays in the enclosing sequence. A declaration landing is reserved for
its lexical scope.

This allows independent decisions before, between and after captures
in one component. The original dependency walk checks every capture
rank precedes the declaration. The earliest rank constrains the scope
opening independently of ordinary transfers. After interval closure
the planner checks the declaration still owns a scope beginning no
later than that earliest rank. Cell lifetime validation remains with
the function builder.

For a contracted value region the enclosing projection retains its
header and exclusive join. A deferred capture or declaration may occupy
either position. If it would disappear inside the region, reject that
proposal before indexing its members. Otherwise translation of one
missing endpoint would discard independent successful regions.

The value-region census marks each change in ordered activation groups
between a vertex and its immediate dominator. Removing the exclusive
join's dominance subtree leaves a connected tree rooted at the header.
Consequently the remaining sites have identical memberships exactly
when only the header may carry a change. The existing boundary prefix
counts these changes together with retained endpoints and transfer
barriers. A nested transfer source or anchor remains excluded even if
it also bears a lexical mark. The outer projection still independently
checks physical edges and resolves all endpoint identities.

For direct forward decisions, a grouped interval is eligible only when the ordered activation groups
agree on every physical edge, including the edge to the landing. A failed
comparison invalidates that site's summary without destroying its child
summaries. The census compares at most two outgoing paths per eligible
site and stores no additional per-vertex memberships.

## Independent guard cuts

A maximal decision can end at a pinned landing or have a nonadjacent
normal continuation. Neither fact invalidates a shorter guard whose
first arm terminates. The reverse census already proves the second arm
starts immediately after that terminal subtree. At publication, check
this earlier landing independently against the same pin and projected
completion restrictions. Retire only the subtree's transfers and the
root's direct edge to the sibling. The next iteration owns the sibling
and its remaining obligations. A pinned sibling itself remains a barrier.
This choice leaves physical order and the maximal summaries unchanged.

## Exclusive continuations with outside predecessors

A direct forward decision can also end at a real continuation reached
from outside its header. Such a join is not a member of the region.
The reverse census tracks each candidate's exclusive end rank, one
physical continuation identity (or all-terminal completion), and the
number of internal nonadjacent transfers. It uses drained indegrees
and scope rows which have not yet been published. A linear site stops
at a nonprivate successor. Adjacent arms compose when all their normal
paths agree on the continuation. A return or throw contributes no normal
target. Its original operation and payload stay at the physical site. One arm may be the direct edge to that
continuation. The chosen cut must be exactly the next rank. A different
landing, competing interior entry or protected site disqualifies the
combination without losing the independent child candidates.

### Cutting a guard before an independent decision

The reverse pass can stop at the second arm even when that arm has no
closed summary. This is legal only when the adjacent private first arm
terminates on every path. The original edge into the second arm is the
sole normal completion of the guard. A bypass to another target rules
out that cut. Pinned continuations and projected completion preferences
still participate in the same selection check.

When both arms compose, retain the maximal summary for outer decisions.
At publication, if the first arm is entirely abrupt and the second arm
contains a decision with a real continuation, expose the latter as
the next sibling. With an adjacent final landing, a nonadjacent transfer
in the second arm proves there is a branch even after a linear prefix. Its entry was proved private during composition, and
the earlier arm cannot reach it. Only the first arm's internal transfers
and the root's direct edge are retired at this cut. The next iteration
owns the remaining transfers. Each rank is visited at most once per
pass. No new edges, control nodes or evaluation sites are introduced.

### Preserving earlier exits

In a projection, a linear chain can consist of phases of a single
statement. Promoting such a chain ahead of a sibling can separate an
existing guard from its continuation without closing another decision.
Only complete branching arms are promoted in projected views.

For a projection with multiple entries, the reverse census also tracks
whether a candidate continuation follows a straight corridor to a
completion. These tails may already have a natural early transfer in
the enclosing loop, handler or function. Leave them with that owner
instead of nesting the rest of the body under each skipping test.
Encountering a new branch stops this preference. A terminal arm in a
decision with a different, continuing sibling is still eligible.

The drained component ownership column stores the terminal ID or absence
until interval selection. This costs no extra allocation, graph walk or
edge lookup. It is a choice between layouts, never a proof that a
return value can move or a cleanup can be elided.

When a join is waiting and both arms are private, the ready walk can
place a closed terminal arm first. This keeps the other arm from draining
the join before the terminal arm is placed. It changes only the proposed
lexical order. Taken and fallthrough retain their physical identities.

Nested transfers freeze the ready order. The reverse census can still
contract an interval in that fixed order. Every anchor stays outside
the interval, and each nested landing contributes an incoming edge. An
outside landing therefore cannot be an interior node. It can be the
exclusive continuation, in which case its label still belongs to the
anchor. A projected normal port never qualifies as a return or throw.
The verifier replays all nested arcs and independently checks the scope
of each real or substituted transfer port.

The enclosing sequence owns the continuation. Its label is retained if
an earlier source still jumps there. Original branch edges keep their
taken and fallthrough placements. An arm tail jumping to the cut has
a join placement and keeps the original edge event, including its copy
schedule. The plan verifier checks every omitted child against this
exact destination. A resuming region has at least one physical edge to
the cut. Every other path ends in a source return or throw. The builder
propagates both height and normal reachability on a reverse preorder
stack. The verifier independently follows original arcs in reverse rank
order using its visitation bytes. An inner guard can move one child to
lexical follow only if the explicit arm cannot resume. Otherwise even a
correct mapping of both targets would let the first arm execute the second.
The resuming root reserves its own follow for the enclosing sequence.
The ordinary guard-chain pass can consume a verified direct body only
after checking its physical skip destination, lexical activation,
expression ownership, evaluation order and edge assignments.

Live Phi sites, explicit capture and declaration endpoints and rejected
declaration cuts constrain the forward proposal in its own view. The
compact outer view translates those facts by its original-node map.
Nested transfers and order groups retain their separate protocols.
An incomplete boundary proof disables the new proposals for that view.
No projected index is reused as an original block identity.

## Immutable normal suffixes and mixed completion retries

The terminal sweep counts mutable follow rows after collecting completion
kinds. A suffix with several physical sinks but only normal ports borrows
the postdominator table, just like a single-sink suffix. Every descendant
is normal-only, so no abrupt preference applies and normal filtering
removes no path. The physical sink count remains available for terminal
discovery. Protection, close and lexical facts still guard placement.

A frozen proposal records whether any mixed branch has a virtual follow.
Without one, extending it with normal follows changes nothing. Otherwise
reuse the normal completion index's mixed rows in reverse topological
order. Any predecessor depending on a changed mixed suffix also reaches
both kinds of completion. Clear old change marks before this extension,
including those for abrupt operands outside the mixed index. Rebuild a
lifting row only if its parent or the parent's ancestry changed. A change
of abrupt preference still requires recomputing the mutable overlay.

## Straight corridors in reaching conditions

An indexed query keeps one DFS frame for a run of linear vertices.
After the first vertex each step needs one physical predecessor, one
successor, no entry or committed role, and a linear completion proof.
Its incoming and outgoing contributions cancel in the cut census.
Every such child is immediately dominated by its predecessor, so it
cannot lower the depth minimum below the first vertex. The last edge
still belongs to the corridor, never to the predicate that entered it.

A query stamp detects a second visit to a folded step. It expires on
the next query. A merge, branch, entry or existing proof resumes ordinary
resolution. A lexical store or protected step rejects the proposal.
Physical operations and edges remain in the source graph.

## Closed abrupt suffixes in reaching conditions

For a disputed continuation T, the query header is its immediate
dominator. If a proper descendant V before T dominates its entire
reachable suffix, that suffix cannot contain T. Otherwise V would be
a closer dominator of T. The terminal sweep records this closure with
the all-abrupt, non-opaque completion set and linearity of every site.
A protected operation, excluded prefix, lexical store or suspended
return test prevents the shortcut.

The first indexed query can therefore resolve V as a bypass without
descending. Its entry still charges the full physical indegree once,
including incoming edges from outside the proposed region. All hidden
edges cancel against internal indegrees. The minimum dominance depth is
V's own depth.

An earlier guard can carry a separate depth constraint. A later query
can still consume a closed suffix when it contains no committed guard
or header. Closure guarantees that V dominates every hidden vertex.
The first query needing this check marks the dominator ancestors of
published contributions, using the existing lifting table and two bits
in each eight-byte reaching row. An abrupt leaf needs only its own
role. Each update stops at an already marked ancestor, and subsequent
queries index only newly published contributions. Speculative DFS
entries never enter the index. Rollback clears the marked paths before
discarding their ownership list. Without the parent column, subsequent
queries retain the physical walk. Recovery independently claims and
verifies the original vertices and transfers.

## Exit ownership and layout

A closed decision may have several terminal edges but occupy one arm in
a flat miss chain. Count every edge for label ownership. Check adjacency,
scope and fallback depth per list for layout, including nested lists.
Protected guards need their own layout proof.

Guarded dispatches and fallthrough dispatches share the same action
walk. Only descend through branches that can capture a break. Stage
each explicit edge to the enclosing block and discard the current arm's
edges on rejection. Finish grouping equal destinations before changing
edge styles. If the switch ends at the block's continuation, these edges
can use an ordinary switch break. If a suffix remains outside the switch,
keep the explicit label and its reference count. Detached continuations
cannot supply this proof for nested exits.

A strict comparison chain can contain a smaller decision region that
joins before the outer switch follow. In the normal view,
consider the remaining miss suffix after at least two keys. Require
the real immediate postdominator of its header to have that header as
its immediate dominator. Exclude the outer follow, existing dispatch
vertices and declared case entries. Both arms would otherwise claim
an unlabelled join inside different clauses.

The root, suffix header and join must share a loop owner. In a cyclic
method a real postdominator alone can overlook an infinite path. On
first demand, traverse the loop forest's forward order backwards.
A sink, a backedge source or a fork with different child endpoints
ends its own proof. Otherwise inherit the common endpoint of all
successors. By induction every path reaches this endpoint before
taking a backedge. Require a nontrivial endpoint postdominating the
join. The immediate postdominator must then be reached on the way to
the endpoint, or be that endpoint. A loop elsewhere in the method
does not invalidate this proof. The endpoint column previously held
miss-corridor test IDs, now captured in the sparse predicate links.

Keep the preceding keys in order and make the original miss destination
the default entry. Undo dispatch ownership through that destination and
clear the suffix case stamps before claiming bodies. This retains the
whole miss corridor and every subsequent comparison in ordinary control.
The clause index of a discarded test is not consulted without dispatch
ownership. A second entry to a body interior cannot become fallthrough.
A distinct shared destination can instead become a separately owned
[dispatch continuation](native-switch.md#independent-dispatch-frontiers).
Withdraw locally when its ownership or activation is unproved.

In physical switch discovery a case entry and each newly reached body
vertex must be dominated by the dispatch root before entering its
ownership log. A side entry, including one into a proposed normal
frontier, withdraws that candidate before port creation. Only its own
claims and clauses are discarded. The outside vertex remains eligible
to head an independent dispatch. An explicitly proved shared follow
remains outside the body and retains its original ingress checks.
The remaining graph must still pass ordinary structural recovery and
the independent edge and tree verifiers.

The transfer census and the action proof use the same break owners.
An intact loop or nested switch can occupy a case directly. Its local
breaks still bind to that inner construct, so the enclosing candidate
does not descend through it to collect switch exits. A labelled jump
through the construct to a proposed case boundary still contributes to
the original reference count and prevents retiring the boundary. A
bare break targeting a surrounding loop remains a barrier.

Fallthrough dispatch uses the binding projection for both region entries
and key order. An omitted expression with no competing projection owns
a source boundary but no executable edge. Materialize the executable
key IDs and closing region IDs in the same reusable scratch vector.
Group keys by physical destination and verify all incoming counts before
publishing any links. The original block cursors retain the boundaries
and the suffixes. The printer marks the elided origins and preserves the
forwarded expression at its single destination. Neither an executable
sibling nor an expression claimed by a loop may disappear between tests.

A sequence of already joined guards can also supply one side of a
nested decision. Each hit must leave the same private block and the
final miss test must leave the outer block. Verify every physical edge,
operand order and join flag before consuming the sequence. For guards
A and B and a final skip C, the outer suffix executes on A || B || !C.
The final test still runs only on the miss of all earlier tests. An
extra effect, alternate arm or different transfer invalidates the fold.

## Projected optional-call continuations

The nullish projection owns the original branch transfers and selects one
representative after the optional call. Before counting label uses, the
readability pass checks the actual list tail against that representative.
A transparent list can retire the transfer only when its owner is in the
same list, every following sibling belongs to that projection or contributes
only a source boundary, and normal completion reaches the very same labeled
block. This does not authorize crossing a cleanup frame, skipping a statement,
or replacing a loop or switch transfer.

Only original edges with the same owner, target and label participate in
the removal count. Any independent use keeps the label alive. The printer
consumes the decision and records a zero-width source range for the omitted
transfer. The call retains its original receiver and exception context.

## Committing projected guard chains

After binding and cleanup projection, direct alternatives and protected
tail guards use the same flat miss-path check. Each action owns its
original block, a single exit to the common target and a physically
adjacent successor. Only the final miss opens a suffix block. The
fallback must be shallower than the original decision list. A statement
between tests, a nontransparent owner or another use of the target
prevents this candidate from absorbing the intervening control flow.

The guard worklist records the selected form and short-circuit adjacency
during discovery. A failed ownership check discards those steps without
writing printer rows. On acceptance a single pass retires the proved
jumps and publishes links without rescanning the original sibling lists.
Try and catch lists have independent worklist slices. Cleanup stays on
the original try statement and the walk never enters the finalizer.

A direct transfer at the end of a protected arm participates in the
same incoming-edge census as conditional transfers. Replacing that
transfer with normal completion is valid only along the proven tail
to the same target. Both paths execute the same cleanup once. A live
jump inside finally can suppress an exception or an earlier return and
therefore prevents the all-edges commit.

Before collecting nested guards, freeze which simple lexical boundaries
have already lost every reference and own no synthetic continuation.
Their tails can participate in the enclosing proof without moving any
condition or declaration. A label live at the start remains a separate
walk root, even if it is subsequently retired. This keeps the walks
disjoint independently of label numbering.

### Shared tails across live lexical labels

The first walk also links a live plain block reached at the normal
tail to its enclosing label. It stops at the first such block. The
links form a forest because each edge goes to a strict lexical ancestor.
Only an actual tail can connect two owners. A later executable sibling,
a projected owner, a synthetic continuation or entry into a finalizer
prevents the link. The dead normal-successor column holds this forest
until projected-tail recovery takes it back.

Stage independent successful guard plans in the prefix of the existing
worklist. Visit each connected component once from its outermost owner
and associate its reachable labels with the same continuation. Tests
may short-circuit across label identities only within their original
statement list. Each proposed transfer keeps its original label for
accounting. When the staged edges exhaust every member's outstanding
references, publish the joint plan directly.

On a partial match, reuse the same owner slots for disjoint sets. Union
all labels participating in the same sibling list. A label appearing in
two lists connects both layouts. Individual tail jumps count against
their own targets without connecting unrelated lists. A missing source
invalidates its entire set, including all short-circuit and else links.
Withdraw only those counts and compact the accepted steps in their
original order. Independent plans remain available for rejected sets.
This needs no new traversal of the statement tree. No condition moves
between the protected body, handler and cleanup.

### Diagnostic evidence for retained labels

Configure a separate build with `-DABCD_TRACE_EXIT_RECOVERY=ON`. The
default build excludes both the evidence vector and the emission hook.
Use the ordinary build for measurements. The diagnostic build writes
one `abcd.exit` line to stderr when rendering a labelled block. It
does not change the generated source. Keep each ABC's trace separate.

* `method`, `owner`, `stmt` and `label` identify the method offset,
  function owner, block and numeric label. `offset` is the byte position
  in this printer invocation, which may be a fragment or counting sink.
  Repeated rendering is possible. Count actual declarations in exported
  files and match them to evidence, never count trace lines as labels.
* `guard` records the independent nested-guard proposal. An inactive
  pass, protected transfer restriction, incompatible layout, absent tail
  and incomplete edge census are separate outcomes. `required` is the
  number of outstanding references on entry. `staged` counts steps
  before the independent proposal is committed or discarded.
* `group` is the outer block ID of the joint candidate or -1 if none
  was staged. `joint` counts contributions for this physical label
  before dependency rollback. `remaining` is the final signed difference
  after later forwarding and retirement. A negative count indicates
  an accounting defect. A new forwarded reference can appear after
  the guard pass. These fields establish local proof outcomes, not
  irreducibility or a unique cause in earlier CFG analysis.
* `guard_list` and `guard_site` identify the most recent rejected
  sibling-list attempt for this target. A declaration that would move
  without a scope proof is `binding`. An already owned suffix, a
  conflicting projection or a rewritten action is recorded separately.
  For `depth` the witness is the containing list, since the proposed
  height belongs to the whole miss path.
* `fallthrough` and `fallthrough_site` describe a strict dispatch
  candidate at the innermost labelled block. Distinguish the selector,
  miss completion, key identity, case action, physical arm transfer,
  adjacency and reference census. The site is the original statement
  ID of the disputed test, action or region. Do not propagate this
  failure to other labels solely because they enclose this block.
* `none` with site `-1` means no recorded refusal for that attempt
  type. A different proposal may still have failed or succeeded.
  Compare evidence by physical method, owner and statement within one
  build. Statement IDs do not identify the same code across builds.

## Nested continuation proofs and layout selection

The control domain owns one immutable view, one root bitmap and its
matching incoming counts and dominator depths. Each committed reaching
region owns a continuation identity. On a later query, a contracted header
counts its original boundary edges and keeps its abrupt alternative. All
hidden interior nodes are strictly dominated by that header, by the
previous incoming-edge census. The continuation itself must still be
visited up to the new cut. Its minimum depth can disprove arm ownership
even when the contracted region has no external entry.

A strict single-entry, single-exit region can also shorten the proof walk.
The reverse completion sweep propagates barriers through the enclosing
region chain, excluding each region's stop. The planner queries from the
immediate dominator of the cut, so a nested region cannot contain the cut.
For an unowned linear region the walk credits every incoming edge of its
real stop and resumes there. Unlike a committed reaching region, this
summary contributes no abrupt alternative. Neither arm can claim a private
path through the interior because both reconverge before the cut. The
physical layout and verifier still consume every original edge. Queries
without this dominance contract retain the full walk.

Only the continuation identity survives a cut change. The minimum is
scratch for the current DFS generation, initialized on entry, available
to cached predecessors only after resolution. A guard cannot stand in for
a header. Without depth data a contracted arm supplies no private witness.
A failed extension publishes no new region. Reset drops all committed
regions and roles together. Storage adds two words per accepted header
in the existing scratch arena, with no new per-vertex column.

For a private terminal tree, StructuralRecovery compares open and bounded
heights during the predicate pass. Both are one at a plain return or
throw. A linear predecessor inherits both. A straight terminal guard has
an existing fixed follow. Otherwise, nesting both arms gives one plus
the larger open height. Choosing a follow leaves it at its open height
and places the sibling under a concrete stop at its bounded height plus
one. Only a strict improvement changes the layout. The two scratch values
borrow the pending and extent slots before the first ownership claim.
The same proof applies inside a projection only when every descendant
is eligible. A handler transfer, close, opaque exit, loop transfer, lexical
store, scope demand or non-linear prefix cannot supply the proof.
Independent skeleton verification retains all physical edge checks.

A private arm may contain nested single-entry diamonds. Before claims begin,
the predecessor slot also holds the height up to the enclosing region's
exclusive stop. A straight line ending at the stop has height one. A full
diamond contributes one plus the greater interior arm height. Compose it
with the continuation by taking the maximum separately for the enclosing
interior, open layout and bounded layout. This keeps a shared suffix at
its original level regardless of its incoming edge count. The summary is
computed in the existing reverse predicate walk. There is no second graph
or traversal. Interior branches with the same immediate postdominator
as their enclosing header contribute only the arm height. The header
alone accounts for the continuation. Each interior step must have a
private entry except at a proved join. A direct arm to the stop requires
a straight sibling up to the cut, so a possible short-circuit operand
cannot inflate the estimate. A protected boundary prevents composition.
Only the original private-arm comparison selects a follow.


2026-10-20. Baseline: `aa545dd4`, including the independently built wtbase.
No source-language premise is added. This round changes control factoring only;
no original operation, value, edge or exception destination is erased or copied.

## Layout of independent terminal trees

During predicate indexing, the normal graph can supply two private terminal
trees with different depths. Each must have a unique entry at every child
and only return or throw leaves. A shared descendant, projection, scope
demand or protected completion disqualifies this preference. The layout
uses it only for a virtual follow in an unbounded task with no stronger
decision or existing straight-arm choice.

The reverse traversal computes one-based heights. A straight continuation
does not add a level. For two branching children of heights a and b, keeping
both under the test costs 1 + max(a,b). Making the deeper arm the continuation
costs at most max(1 + min(a,b), max(a,b)). Keep ties unchanged. Heights are
temporary and occupy the owner extent field before the first ownership claim.
Predicate slots retain only the preferred direction. Rollback and replanning
therefore never read an overwritten height. The original edge verifier still
checks the selected layout.

## Diagnosis before the change

`ControlError(3)` is `kCrossEntry`; `ControlOwnershipError(0)` is `kDuplicate`.
It records two lexical traversals claiming the same original control vertex.
It does **not** prove duplicate bytecode or authorize deleting an operation.
The following are fresh `abc_semantic --record-source --language-source` results,
with decoded PCs and the original control graph checked independently. Bounds
are `[first, stop)`; `exit` is the virtual exit. Graph/probe evidence is under
`build/review/control-ownership/` (untracked).

| Record / method | Duplicate and competing regions | Actual constructs / source meaning | Proof group |
|---|---|---|---|
| o18/57687 / m58255 `handleMessage` | B23 PC297, regions `[21,26)` and `[23,26)`; B21 PC261 branches to B23 (e31) or B22, which also reaches B23; switch test B3 PC45 independently reaches B23 (e6) | `switch (message.type)`: `sendMessage` conditionally calls its helper and deliberately falls through into `closeServer`. B23 contains real property reads/calls, not an empty epilogue. | Native switch/fall-through region ownership; not changed. |
| o19/18254 / m18564 callback | B15 PC562, arc27 B20 PC545 → B15; regions `[20,19)` and `[12,19)`. B12 PC542 → B14 PC547 (pause call) → B15. | A switch after the device-reporting counted loop. The old-device case contains `audioRenderer?.pause()`; its skipped/called paths share the same break jump. The loop is present but is **not** one of the duplicate owners. B15 is a jump to B19 PC570. | Shared normal switch/optional join. Could use an independently proven transparent jump port; not changed. |
| o32/40109 / m40670 `isEqualNodeOrPromiseOrFunction` | B8 PC208, incoming e0 from B0 (also e2 from B1/e10 from B6); regions `[8,2)` and `[5,4)`. B4 PC160 returns the equality call; B5 PC189/B6 PC196 share the early-return B7 PC203. | Nested short-circuit tests, early returns, then shared continuing type tests. Choosing private return B4 as a decision follow lets the inner region walk into B8, which the outer guard also owns. | Shared abrupt-tail factoring (implemented). |
| o38/13920 / m14655 click callback | B30 PC928, arc35 B23 → B30; regions `[17,exit)` (PC470) and `[4,exit)` (PC81). Guard predicates B9/B10 share B11 PC257 (`popMessage(); return`); B20/B21 share B22 PC565 with the same early-exit purpose. | Switch dispatch with guarded READ/VERIFY and WRITE cases, each followed by ordinary case completion. The early return has two predecessors; the final return is the continuing join. | Shared abrupt-tail factoring (implemented). |

Thus there are two witnesses in the largest common proof group, and two separate
switch/join obligations. The latter are not folded into this fix.

## Algorithm and independent check

The existing region census remains first. A successful census returns the exact
old plan. Only a duplicate claim can request **one** follow refinement, before
any independent verification; there is no retry of a failed verifier.

On the already acyclic normal/projection view:

1. Compute real all-normal-path postdominators, entry dominators and ReachMeet
   once, using the existing topological/LCA indexes. Scoped entries participate
   as separate virtual-root successors.
2. A candidate abrupt suffix has one actual terminal completion boundary, all
   paths reach that boundary, and its entry dominates every reachable vertex
   (ReachMeet equals the entry). It may contain arbitrary effects and internal
   diamonds. Those effects are still emitted exactly once. Normal try exits and
   unknown completion ports do not qualify.
3. Multiple incoming edges are permitted when the entry's immediate dominator
   supplies a branch arm postdominated by that entry. This is an all-path proof,
   not a direct-edge/PC/operation-template requirement.
4. The disputed continuing vertex must lie **outside** a candidate suffix.
   Dominator LCA checks this without scanning a suffix per query. The continuing
   region itself cannot be reclassified as an early return.
5. Refine lexical follows around these abrupt suffixes, retaining all original
   arcs. A refined follow is not real postdominance: a regional decision prefix
   must still reach its predicate on every path. A private abrupt fallback is
   not allowed to become the follow of a continuing arm with outside entries;
   that guard stays ordinary if/else instead of being folded into a decision.
6. Re-run the bounded layout census once. Any remaining conflict retains the
   typed ownership/continuation refusal. `VerifyControlSkeleton` /
   `VerifyControlRegions` independently check every original arc, unique vertex
   ownership, termination, entry and loop scope. TreeFlow and recovery continue
   to verify execution/exception correspondence; none of their checks changed.

No shared block is duplicated, even when it contains only a jump/constant return.
In particular this does not grant general shared-arm-prefix ownership or solve
switch fall-through. Conditional-arm edge corridors not representable by the
existing decision model remain typed refusals; linear block splitting, arbitrary
internal terminal-region diamonds and control-ID permutation are tested.

Two DAG layout passes, each with logarithmic LCA queries, remain
`O((V+E) log V)`. Shared summaries, optional terminal identities and every existing
recomputed work array are charged through `ControlQuota::Size` before allocation;
work from the incomplete first census is charged too. Exhaustion cannot produce
a plan. All exceptional routing and source binding identities stay original.

## Results

| Record | Before | After under source contract |
|---|---|---|
| o18/57687 | duplicate B23 | Unchanged |
| o19/18254 | duplicate B15 | Unchanged |
| o32/40109 | duplicate B8 in m40670 | Ownership passes; `FunctionTreeError::kControl > TreeObligation::kDecisionPrefix > DecisionPrefixError::kPrefixArms`, op183 PC476, block/control15. This next obligation is not changed here. |
| o38/13920 | duplicate B30 in m14655 | Complete, in both flag sets |

Both 40-input comparisons against wtbase: **537→538/620** previous flags and
**591→592/620** source contract; no regressions and no text changes to previously
complete records. The only new completion is SendCommandComponent. The generic
export helper counts metadata-only planned paths too (1,007 manifest rows);
the established executable-record denominator remains 620.

Original source, evaluation only:
`samples/applications_app_samples/code/DocsSample/DriverDevelopmentKit/ScsiPeripheralDemo/entry/src/main/ets/component/SendCommandComponent.ets:135`.
Its `switch (this.index)` READ/VERIFY cases become the following native guards;
the original call and property-read order is retained:

```js
// Original lines 140–151: case READ: case VERIFY:
//   if (this.blockStartAddr == -1 || this.blockNum <= 0) {
//     this.popMessage(); return;
//   }
//   if (this.index == READ) ...readBlockData(...);
//   else if (this.index == VERIFY) ...verify(...);
//   break;
} else if ($value0 === CommandType.READ || $value0 === CommandType.VERIFY) {
  if ($local0.blockStartAddr == -1 || $local0.blockNum <= 0) {
    $local0.popMessage();
    return void 0;
  }
  if ($local0.index != CommandType.READ) {
    if ($local0.index != CommandType.VERIFY) {
    } else {
      RpcTool.getInstance().verify($local0.blockStartAddr, $local0.blockNum);
    }
  } else {
    RpcTool.getInstance().readBlockData($local0.blockStartAddr, $local0.blockNum);
  }
}
```

The WRITE, INQUIRY, REQUEST_SENSE and READ_CAPACITY cases retain their calls and
early returns in the same if ladder. This is source recovery, not a printer
cleanup; no changes to the printer or to a successful existing plan are made.

## Tests and SDK comparison

- `control_shared_terminal_test`: 200/201/400/800 internal diamonds, linear
  block splits, control-ID permutation, normal/projected views, mutations of
  owner/arm/follow/entry and normal-vs-abrupt ports. Original block/edge counts
  remain exact. Each byte/work minimum passes and minimum-minus-one refuses.
- `shared_terminal_cli_test`: real es2abc fixture, three functions including the
  same guarded dispatch **inside** a user try/catch; 1,440 Node observations per
  flag set. Getter/call throws, receiver, changing predicate results and ordering
  are compared; five source mutants must change the observations.
- `shared_terminal_record_cli_test`: extracts only the real recovered callback
  with Acorn and independently executes the original .ets callback (never an
  engine input). **4,176** scenarios per flag set, including changing index
  getters, all cases, invalid ranges/data and getter/call exceptions. The entire
  published record passes `node --check`; erasing early returns is detected.
- `tree_failure_cli_test` now asserts the new record's completion and exact
  agreement between `abc_semantic` and the manifest.
- Full build passed; fixed source regression **65/65**. Final requested sweep
  **156/162**, with six known baseline failures (see status entry).
- OS peak-RSS reports from repeat full cohort runs: largest child 40,321,024
  bytes. Sum of the four largest child peaks plus the Python coordinator peak
  is a conservative aggregate bound of **164,216,832 bytes**, below 1 GB.

Pinned compiler SHA-256:
`4d921b123d050309231436be967860a2facb79cd2c241b5b37f3b08f74b54bca`.
Commands/hashes are also in the fixture README. `grouping_bytecode.py` compiled
both independent source and emitted fixture with default optimization and O0;
identifier-valued string export aliases were adapted identically on both sides.
The source's declarations were separated from their export clauses only to give
the checker the same export-alias spelling; no body was edited.

Per mode, `classify` and `func_main_0` match **exactly**. `dispatch` and
`protectedDispatch` differ: the recovered reversed if ladder uses `strictnoteq`
instead of `stricteq` and lays out mutually exclusive arms in reverse order;
branch destinations, feedback-slot numbering, jump labels and O0 register/copy
placement follow that layout. The protected method's handler still covers the
entire dispatched body and reads the caught exception in the same handler.
No exception route, getter, call, return value or receiver is removed. The whole-file literal/module metadata and method ABI are unchanged in this
fixture; the documented method-layout differences are not normalized away. Full diffs and exact
method comparisons are retained under `build/review/control-ownership/fixture-bytecode-final/`.

These are **not** whole-file bytecode-equality passes: the strict checker reports
one differing record at each optimization level, and its grouping-only token
check correctly rejects a source-control rewrite. No normalization/allowance was
added to hide it. Original-edge TreeFlow/recovery, the independent verifier and
the Node differentials supply the semantic correspondence for the two changed
method layouts. The SDK and Node do not execute these fixtures on Ark runtime.

## Catch completion and the projected success edge

NormalExits owns the successor map for the current statement projection.
For a try without finally, the success store must be its actual normal
successor. A retired wrapper must have one visible child, no live transfers
and no scope obligations. Only inert stores into closed private temporaries
can move inside the protected body.

A catch must bypass that store on every path. A direct exit or a complete
terminal choice must account for all uses of the owner label. Stage the
choice IDs and commit only after checking the entire partition. A fallthrough
arm, competing projection, or different successor preserves the original
layout. Methods without an eligible handler skip this label scan.

CompletionSite resolves a block tail through the same binding boundaries
for catch partitions, nested decisions, joined predicates and ordinary
alternatives. A populated action stages its physical jump ID in the existing
choice slot. Predicate choices retain the original decision ID. A closed
partition validates every leaf before changing any branch layout. No
additional statement index or copy of the projected list is needed.

Predicate partitions use the same binding boundary proof. Raw list length
cannot lower-bound the number of outgoing transfers when binding recovery
elides expressions. Check the visible operands, requiring exactly one for a
joined wrapper and at least one for every nested disjunction. The owner still
has to account for all physical exits. At commit only visible predicates
introduce separators. Boundary positions remain available to the printer,
and a competing statement or loop projection rejects the partition.

Conjunctions follow the selected physical edge at each decision. A projected
miss must be an empty block without lexical or capture obligations. Only
one visible child may connect successive conditions. Stage the terminal
jump, then walk its existing parent links to publish each operand and
polarity after the owner census succeeds. No temporary expression tree or
condition replay is needed. The printer consumes those polarities and keeps
both original arm positions, including the elided one. A failed suffix or
miss proof leaves all provisional links untouched.

For a conjunction ending in a disjunction, the selected leaf block is
the staged identity, even when the head and leaf have opposite polarities.
The same parent walk commits direct exits and multi-exit predicates. The
leaf owns the disjunction, the head owns the enclosing negation, and each
intermediate operand uses its own physical edge.

A guard list may target the common continuation even when its last
statement leaves by a different completion. Structural recovery checks the
retained tail after projection. A normal path from that tail would still
enter the outer fallback and disqualifies the rewrite. Otherwise, stage
the guards together with the outer alternative. Hits fall through to the
common continuation, misses execute the retained tail, and only the outer
miss enters the fallback. The existing label census must account for every
edge before either change becomes visible.

Adjacent guards test the conjunction of their miss conditions. Record
each physical hit direction independently and preserve prefix effects
inside the original arm. Exception handlers, iterator cleanup, moved
tails and nonempty opposite arms cannot be assumed transparent.

A chain extended through an empty projected arm can end in the same
closed partition as a chain joined earlier. Recover the selected arm at
each level from the partition site, even for opposite gate polarities.
The partition owns its outgoing edges. The chain only owns the operand
links and the outer miss. In particular its final physical statement is
not an additional jump to retire.

Guard collection excludes the final visible decision from sibling
ownership. The tail walk enters exactly that decision, including when
nonexecuting binding boundaries trail it. A staged guard stores the
physical edge ID in the existing slot. Its decision is the parent of the
edge's block. Commit therefore retires the proven transfer without a
second scan or a new per-statement index. Forwarding uses the same
boundary check before treating an elided guard as consumed.

### Loop completion through nested regions

The existing lexical walk marks labelled transfers whose nearest break
owner is a loop in a spare completion bit. When the direct tail proof
misses, the local transfer walk stops at the first loop inside the target
block. A switch, a rewritten owner or reaching the target first prevents
shortening. Compare the loop's projected normal successor with the
target's successor. Statements remaining inside the loop are skipped on
both paths. A sibling after the loop must still block the rewrite.

The loop-to-target path accepts ordinary blocks, decisions and simple
try/catch without finally. Cleanup inside the loop stays on the original
abrupt path, including iterator close. This proof never moves a result
write across cleanup and does not allocate a second successor table.

### Equivalent normal and labelled completions

During exit forwarding, compare the continuation at the end of a plain
labelled block with the continuation immediately following it. For a
sequence of ordinary member calls ending in a return, require identical
receiver and named property paths, argument order, binding identities,
literal values and return mode. Reject computed keys, spread carriers,
projected operands, declaration scopes and intervening statements.
The two sites must be direct siblings of their respective entry blocks.

Each path still evaluates the complete sequence once, after leaving the
same protected regions. Calls and getters may throw. No operation is
moved ahead of a cleanup or across a catch boundary. The existing label
index collects equivalent pairs before any edits so a chain can share
its final suffix independently of label order. The normal-tail walk then
threads the newly adjacent labels. The printer only elides the retired
statements, keeping their source-map entries.

## Iteration completion versus guarded suffix

The normal successor walk can refine a group of skip guards when their
shared target leads directly to the same iteration boundary. Check the
lexical loop owner or verified header update once. Require a complete
census of direct guard arms, empty opposite arms and a nested payload.
Commit the whole group using the existing alternative scratch. Each test
stays at its original evaluation site. Guard selection already retired
the references. A visible sibling effect, protected transfer or partial
group keeps the old layout.

## Lexical evidence for a terminal expression

Only a closed region can transfer the unique following return or throw
to its original exit. Keep the expression intact. When an intervening
scope introduces bindings, inspect the receiver, computed keys, binary
operands and ordinary member-call arguments with a reusable worklist.
Every free local must retain its storage and have an unprojected reference
in the insertion environment. Consecutive sibling tests immediately before
the final jump can witness distinct bindings. A read inside a branch arm
cannot witness the surrounding scope. The proof concerns spelling and
visibility only. It never assumes a condition still holds or moves a read
out of its expression. Missing evidence keeps the existing layout.

The two scratch vectors reuse the statement phase arena and are cleared
between candidates. They hold IDs only. No candidate keeps a borrowed
reference after the decision or alters control graph ownership.

## Switch completion at a decision tail

A case list may lend its enclosing switch completion to the same tail
walk used for implicit returns and loop latches. For an interior clause
the witness is an explicit physical break to that switch, with no other
work after it. Only the final clause can supply implicit completion.
Default has no special status. The original break stays on the success
path and the new guard exits the same switch on the skipped path.

Walk only the retained terminal arms. A nested switch, loop, handler,
label, pending cleanup or intervening effect blocks inheritance. Never
infer a break from two adjacent case labels or from matching output
text. The printer receives the chosen transfer and its arm polarity.

## Depth of a proposed miss path

During the existing sibling walk, combine each moved subtree's decision
height with the number of preceding miss arms that actually contain it.
The unchanged prefix has no contribution. Linked bare guards share one
predicate, so the later term is measured at the first term's level.
This distinguishes a deep computation before two independent guards
from the same computation below both guards.

This estimate selects among layouts only. Physical reference accounting,
declaration checks, exception ownership and eligibility for flat ladders
are unchanged. When nested choices or protected guards can add depth to
another list, keep the conservative combined estimate. No extra tree
traversal or per-statement storage is required.

## Alternative member returns

Before moving an outer return to an earlier exit, check for a matching
return at the end of the preceding labelled block. With adjacent physical
tails, no introduced binding and no cleanup boundary, both paths may use
the outer copy. Invalidate the inner terminal fact and let the normal
successor walk decide which jumps now have the same destination. A sole
redundant transfer can also leave an empty arm. Preserve the predicate
with the corresponding polarity when the opposite arm is independent.

Compare the receiver and each member access, including lookup mode.
A computed key must be an unchanged read of the same binding or an
identical literal. Reject replacements, different keys and unproved
expressions. This is a control-flow join, not a property-value cache:
the retained path still evaluates the base, key conversion and getters
in order, once, with the same exception context.

### Loop entries in guarded suffixes

A loop initializer can own an omitted expression without losing its
original boundary. Treat the complete entry and its loop as one unit
when deciding whether a conditional may enclose the suffix. Require a
verified loop header, contiguous expression roots, exact source
boundaries and matching reverse owners. Follow the same ordered entry
path through unlabelled, unbound blocks as loop planning. Descend only
at the next physical child and consume every root before reaching the
loop. Each root retains its own block and child index. Never climb out
of a block, cross a capture or skip an intervening effect. Reject
declarations, competing projections and rewritten roots.

Return the outer slot containing the loop, keeping all wrappers and
their remaining statements intact. Neither the initializer plan nor
the printer changes.

Consume the initializer range only in the guard analysis cursor. The
loop itself still participates in visibility and depth measurement.
Guards on opposite sides cannot short circuit across the loop even if
all its initializer expressions have been omitted. As with every other
guard, commit only after accounting for all incoming transfers. A stale
or partial entry cannot justify crossing an otherwise opaque projection.

### Lexical confinement of a disputed continuation

The reverse completion sweep already marks whether a physical suffix
can reach a declaration or capture. When a header reaches an endpoint
but its candidate continuation reaches none, that continuation cannot
dominate the pair. Reject the cut before constructing the demand index.

During scope initialization retain the common dominator if all pairs
have the same one. For every nonempty reachable subset the meet is then
that same node. Check it directly, without allocating a reachability
column. Otherwise build the paired endpoint index lazily, ignoring
successor rows whose suffix has no endpoint. Keep both endpoints of
each pair even if only one is reachable from the disputed header.
The scope index, suffix marks, entry set and dominance table belong
to the same structural recovery invocation.

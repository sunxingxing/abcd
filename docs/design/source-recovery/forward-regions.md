# Forward control regions

Status: normal DAG and natural-loop forward fallbacks **enabled** after existing
structured, forwarding and switch recovery. Latest full big.abc acceptance is
12,327 complete records (+2/-0 versus the preceding12,325); all previous complete
sources are byte-identical. Initial normal-DAG acceptance recovered17 records.
This does not complete big.abc or phased-exception integration.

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

Discovery uses O(V + E) work and O(V) auxiliary storage. Verification scans
coverage, reachability, original adjacency, forward ranks and scope openings/
closings independently; it does not repeat sorting or interval discovery.
Non-adjacent edges must have an active lexical target. All allocations and
iteration are charged to the existing ControlQuota. Cycles and extra entry
roots have typed refusals; they are not silently rewritten.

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
these fixtures, not general Ark execution or big.abc acceptance.

The full export and syntax check completed in 340.2 seconds. Sum of three
exporter peak RSS values was 718,258,176 bytes. Fixed regression passed 81/81;
compiled-source tests passed all three groups. All 17 newly complete records have
unchanged structural metadata/declarations. The emitted getBooleanValue method
5987786 additionally matched an original-instruction-CFG oracle in 13,248
controlled-dependency cases, including thrown undefined; deleting a break was
detected. This is not Ark/device or whole-application execution. Evidence lives
under `build/review/codex-big-control-owner/final-validation/`.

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
- Keep O0 source/ABC, fixed/source and full big.abc zero-regression/RSS acceptance
  for further recovery changes; current remaining refusals are not completion.

## Live loop-projection evidence (2026-11-13)

The accepted engine at `1a3149d8` still refuses record3956114, method3958728.
A diagnostic-only rebuild of `control_plan.cc` captures the final failed borrowed
projection: 122 vertices, 166 arcs, entries0/1, duplicate vertex79 on arc108.
The competing regions are79..97 and78..97. Locally,75 reaches79 or76;
76 reaches78 or77;78 reaches79;77 and79 reach97. Bounding both arms by97
cannot own79 twice. Omitting79, cloning it, or treating77 as an unconditional
loop exit is not an admissible fix. These numbers locate evidence only; no
production recovery may dispatch on them.

A reachability census assigns every projected vertex to exactly one root:
entry0 owns18 vertices/22 arcs and entry1 owns104 vertices/144 arcs. No vertex
or arc crosses these components. Dense local IDs retain an explicit original-ID
map; the isolated probe copies vertex termination/statement facts and original
successor ordering. Both components pass `BuildForwardLayout` and the separate
`VerifyForwardLayout`: respectively9/97 scopes,332/2078 build work and148/1052
verification work. This establishes layout feasibility for this input, **not**
source recovery, loop semantics, phi-transfer fidelity or end-to-end acceptance.

Evidence is under `build/review/codex-big-bytebuffer-next/`:
`control-values2.log`, `control-projection.json`, `projection-layout.cc`, and
`projection-layout.log`. The diagnostic exporter has no production changes;
its output retains the same refusal. The probe is not part of the engine and
its local numeric mapping is not a proposed semantic adapter.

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
flow checking, and full big.abc zero-regression/RSS validation. No recovery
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
The captured122-node/166-arc projection now passes as one forest with original
IDs:106 scopes,2539 construction work,1202 verification work. Native layout/tree
and Node source regressions pass. This is the layout prerequisite; loop plan,
source emission and flow verification integration remain outstanding. No new
big.abc record is claimed complete, and no full-corpus/RSS run was performed for
this prerequisite-only change. Evidence: `forest-projection-layout.log`,
`forest-final-build.log`, `forest-final.log` under the diagnostic directory above.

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
The captured bytebuffer projection independently verifies as a375-node control
plan with166 retained projected arcs and2 outer entries; construction work4341,
verification work3619 (`forest-control-projection.log`). This is still a borrowed
projection plan, not a recovered function or whole-record acceptance.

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

The actual bytebuffer record now advances past method3958728 to method3958840,
PC385, CallReferenceError1. The record remains refused. Focused evidence is
`build/review/codex-big-bytebuffer-next/loop-forward-focused/`; full acceptance
is tracked separately under`build/review/codex-big-loop-forward/final-validation/`.

The loop integration passed full big.abc acceptance:12,327 complete /1,592 refused /
55 nonexecuting records, +2/-0, with all preceding12,325 complete sources and all
13,974 metadata/declaration pairs byte-identical. Published syntax passes. Export,
merge and syntax took368.7 seconds; conservative aggregate peak RSS was841,515,008
bytes. Fixed regression passed81/81 (187.49 seconds), compiled-source differential
passed3 groups (54.570 seconds), and decoded Node tests passed64 graph variants /
6,400 scenarios /64 negative mutations. Final reverse-numbered loop/budget checks
passed1.01 seconds. Full evidence lives in the acceptance directory above.
No Ark/device or whole-application execution is claimed; the next bytebuffer
CallReferenceError1 at3958840/PC385 and phased-exception integration remain open.

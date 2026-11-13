# Forward control regions

Status: normal single-entry DAG fallback **enabled**, after existing structured,
forwarding and switch recovery. Source/flow and full big.abc regression accepted:
12,312 complete records (+17/-0), with all previous 12,295 complete source files
byte-identical. This does not complete big.abc or loop/exception integration.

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

- Extend beyond normal DAGs only with distinct, verified loop and exception
  projection identities. Their original typed refusal is currently preserved.
- Broaden decoded/source tests to shared-effect suffixes and retain exact phi
  transfer boundaries, including edges sharing targets or operands.
- Resolve guarded-member projection and the separately diagnosed remaining
  structure/decision refusals without cloning effects or re-reading callees.
- Retain terminal completion and lexical binding activation; never make a try
  exit, loop transfer or return into an ordinary fallthrough.
- Keep O0 source/ABC, fixed/source and full big.abc zero-regression/RSS acceptance
  for further recovery changes; current remaining refusals are not completion.

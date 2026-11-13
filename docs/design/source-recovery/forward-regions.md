# Forward control regions

Status: layout and normal-DAG control-plan construction/verification implemented;
**not connected to decompilation**.
This does not resolve the current control ownership refusals or authorize source
publication. The accepted big.abc output remains the `9504fef9` baseline.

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

## Required integration, still incomplete

- Enable the fallback only after FunctionTree and TreeFlow integration below.
  Keep normal, loop and exception projection identities distinct.
- Emit labelled BlockStmt/BreakStmt with original edge origins. Emit each edge's
  phi transfer at that exact boundary before the break, including edges that
  share a target or have identical operands.
- Extend FunctionTree and TreeFlow correspondence for these wrappers/exits;
  ControlForward remains epsilon-only and cannot carry this meaning.
- Retain terminal completion and lexical binding activation; never make a try
  exit, loop transfer or return into an ordinary fallthrough.
- Re-run the O0 source/ABC cases and affected actual methods, then fixed/source
  and full big.abc zero-regression/RSS acceptance before claiming any recovery.

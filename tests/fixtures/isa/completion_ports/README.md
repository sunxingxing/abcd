# Completion ports

Real JavaScript compiled with the pinned SDK es2abc `--module --merge-abc
--extension=js --opt-level=0` command form. `manifest.json` records exact commands,
compiler identity and source/ABC SHA-256s. ABCs are inputs, never mutated by tests.

`ports.js` has eleven positive exports. The Node oracle compares 6,578 executions
of original and emitted modules: nested close ordering, `return` getters/calls,
non-callable methods and primitive results, pending return/throw priority, ordinary
catches, array-pattern closes, iterable selection, returned identity and async
suspension. This is source/Node differential evidence, not an Ark execution claim.

`single_iteration.js` now completes through the separate logical single-pass
scope proof, adding 598 differential executions (7,176 total). The async visit
records logs before and after suspension.

`ordinary_siblings.js` exercises an ordinary catch before a nested iterator
close and another after it. Its O0 output passes 1,200 Node comparisons,
including normal fallthrough, handling a thrown object, a second throw from
the handler, and close errors whose original priority must be preserved.

`forwarded_close.js` exercises shared ordinary and iterator-close failures
through one or two transparent handlers, including two independently addressed
rethrow edges and an outer labelled break. The O0, O1 and O2 builds each pass 2,392
Node comparisons. The native tests also check the closed state and the fresh
entry on each physical rethrow edge.

`relay_closed_gate.js` supplies the same earlier catch selection to two
physical rethrows. The O0, O1 and O2 port tests verify the bypass for a proven
closed incoming arm, preserve the ordinary close root, and reject an added
unproved arm or a different selector owner. `post_close_inner_catch.js` keeps an observable handler
and cannot publish a transparent relay gate.

`nested_relay_closed_gate.js` forwards the same exception through two catches.
The second catch also receives fresh exceptions directly. O0, O1 and O2 exercise
the composed closed route through both rethrow exits, retain ordinary close
roots, and reject a certificate that turns a conditional input into an
unconditional one.

For each of these four ABCs, run the shared `tests/integration/relay_closed_gate.js`
script with the previewer oracle below, passing the module record and export
`run`. The script is compiled as an API 24 script at O0. The manifest stores
SHA-256 of the compact JSON trace (without a newline). Each recovered module
runs the same 108 cases under Node. A failing cleanup on the return path
re-enters cleanup in the compiled ABC, so comparing with uncompiled JS alone
would give the wrong expected event order.

`caught_body_close.js` catches a close failure from a return inside the inner
loop body. On success, the same return continues through the outer iterator's
close. O0, O1 and O2 exercise the shared qualified tail and require an ArkTS output.
The Node oracle exercises the emitted syntax, and the pinned Ark compiler and
VM were also used to compare the original and recovered source behavior.

`caught_close_exits.js` catches a failure from the same inline cleanup and
then returns from the catch or breaks the outer loop. These paths can preserve
the cached `next` callee and still require Ark's close placement. Both O0 and
O2 check that an already-closed iterator does not repeat its close effects.

`retained_cleanup.js` keeps observable cleanup in ordinary control after
native iterator close. Both optimizations test payload identity, exhaustion,
the `return` getter and call, and cleanup throws. The C++ test checks that the
same handler retains an open route with native close effects and a closed route
with only a preserving bypass. The source test also retargets a condition in
a temporary O0 copy so the same cleanup has a fresh incoming edge. That copy
must be refused because the closed-only proof no longer applies.


`closed_throw_snapshot.js` updates a local in cleanup, then calls an operation
that can throw into an outer catch after the iterator has closed.
`closed_throw_join.js` supplies either of two reaching values before cleanup.
The O0, O1 and O2 fixtures each check 66 cases covering early exit, exhaustion,
close getter and call failures, throws before and after the store, and caught
payload identity. The Node harness checks the recovered behavior against a
trace digest recorded by executing the original bytecode with DevEco's Ark
preview runtime (`libark_jsruntime.dylib` SHA-256
`eba3ca34a209b8afe839fd80e72ee6604e351ca512fc2b83409aba349c288897`).

`selected_close_guard.js` returns a selected captured value or a literal
from nested iterators under an ordinary catch. The catch observes the last
saved local if either iterator's getter or close call throws. The O0, O1 and O2
builds each compare 252 Node executions, including both selection arms,
empty steps, a saved local from the preceding iteration, and missing or invalid
return results. Both builds exposed a selected guard snapshot that was
previously emitted as a separate statement.

`outer_continue.js` still lacks a native iterator continuation proof.
The approximate route replays the physical calls. In these ABCs the outer
return method overwrites the saved next method before the back edge, so the
next advance invokes it again. The trace checks that order and receiver.
The patched terminal guard also requires physical replay. Its false edge
selects 42 with an open iterator and must close exactly once.
`user_try_ports.js` exercises an ordinary enclosure around array-pattern and
iterator closes and passes 598 Node comparisons.

Run the registered `isa_completion_ports_source_test` and `completion_ports_scale_test`
using CTest. The latter runs `completion_ports_test --scale` and checks the original
and forwarded paths in process. The C++ unit test additionally mutates certificate
edges, payloads, contexts, guards, closed routes and coverage, and rebuilds
equivalent register/copy/block variations. An unrelated
multi-exit ordinary try remains refused.

`retained_close_return.js` preserves two pending returns. A successful native
close reaches the expanded cleanup, and the original Catch still owns failures
from the getter, invocation and result check. Both optimization levels prove
that each physical normal port reaches its own cleanup and return. Retargeting
one physical port invalidates only that route. The source test checks ArkTS
publication, selector initialization and reset, and the two corresponding
cleanup arms. `replaced_close_return.js` exercises two overriding finalizers,
one returning a new value and one throwing it. Neither can use the preserving
return proof. The native route for `post_close_inner_catch.js` reports an
unproved retained continuation. The approximate route compares return, break,
normal advance and both catch outcomes against the original JS. Cases marked
`physical_replay` must remain explicitly approximate and omit no members.
The `native_refusal` field records the earlier native diagnostic for reference.

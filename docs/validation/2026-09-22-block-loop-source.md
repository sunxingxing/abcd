# Single-Block Loop Source Validation

Design and remaining limitations: [block-loop-source](../design/block-loop-source.md).

## Verification

- Initial valid self-loop test failed against the new API delegating to the
  old acyclic path; it passed after the loop implementation.
- Debug CTest **73/73**, 24.78 s. The old CLI fixture expected rejection of
  all loops; it now checks self-loop acceptance and separately rejects a new
  multi-block cycle fixture. Existing acyclic API still rejects both shapes.
- ASan/UBSan C++ fixtures and generated-source Node tests: **6/6**, 3.13 s
  (`block_loop_body`, `acyclic_body`, `accumulator_flow`, `block_order`).
- Independent review found no outstanding semantic, budget or complexity issue.
- 1,000 small random CFGs compared against an independent DFS cycle oracle;
  source scaling covers 200/201/4,096/65,536 consecutive single-block loops.
- Explicit tests cover first/later iteration accumulator state, Hole backedge
  replay, resetting before reads, forward labels across consecutive loops and
  bypasses, output/nesting/memory limits, and no partial preflight output.
- Node executes both exact branch predicates, repeated Proxy calls without
  property lookups, original thrown-object identity, non-callables, conditional
  bypass and infinite loops terminated by a callee exception. No Ark runtime
  execution or full differential claim is made.

These are body-emission probes with hypothetical ABI-correct local bindings,
not reconstructed function wrappers or complete record source files. No complete
record has been published. Multi-block loops, exceptions, lexical/module/capture
bindings, final function allocation semantics and full record output remain
required work; the modest coverage gain does not change the original goal.

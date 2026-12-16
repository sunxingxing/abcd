# Outer iterator values through nested closes

`close.ts` exercises the outer key on both sides of the inner iterator's early
exit. `forward.ts` exercises the outer key after a protected inner iteration
and its handler. The O2 fixtures used to reject an original scalar transport
in the projected-away control. The O0 fixtures exercise equivalent source
behavior with different register allocation and protected ranges.

Use the es2abc compiler pinned in `tests/fixtures/isa/construct_spread/manifest.json`.
From this directory compile each `NAME.ts` with
`--module --merge-abc --extension=ts --target-api-version=18
--record-name=outerIteratorKey --source-file=NAME.ts --opt-level=N
--output=NAME-ON.abc NAME.ts`, substituting `close` or `forward` and `0`, `1` or `2`.

| Artifact | SHA-256 |
|---|---|
| `close-O0.abc` | `b3c6de4e66c6d09798e48e0bc9bf38e4a4bd66f322290b3d3b1282181f27bf96` |
| `close-O1.abc` | `5ca234846290502748c66804244b1e81487485c420f06b5e885108f5c457ec63` |
| `close-O2.abc` | `5ca234846290502748c66804244b1e81487485c420f06b5e885108f5c457ec63` |
| `forward-O0.abc` | `b2f859e5fe4feb900632f5bb1b063862a183756c73966235e2fe9e268e2dd52d` |
| `forward-O1.abc` | `6fc281828ec1d522e182c51df84cf8a39188d62c47ed4adb127e6920323a2ad9` |
| `forward-O2.abc` | `6fc281828ec1d522e182c51df84cf8a39188d62c47ed4adb127e6920323a2ad9` |

The Node oracle compares live outer-key identity across successive iterations,
inner exhaustion, break, getter and call exceptions in iterator close, and
exception forwarding. It also checks property reads and observable body order.

# Awaited iterator progression and closing

`loops.js` is the input to the pinned DevEco `es2abc` compiler. The regression
runs the original exception-flow and value analyses on each ABC, verifies the
step and close awaits independently, then checks all observed rejection and
completion pairs. It exercises natural exhaustion, early return, `break`, a
caller `catch`, an explicit body `await`, and a synchronous loop enclosing an
asynchronous one. The verifier rejects a missing step await or an unrelated
close await. The checks cover the original protocol and its phases.

`awaited_iteration_source_test` also runs the normal record exporter. It
compares its source against `loops.js` in Node using 864 combinations of loop
form, iterator behavior, early exit, and body failure. The comparisons observe
both the implicit iteration and explicit body awaits.

Compile with `--module --merge-abc --extension=js --record-name=awaited_iteration
--source-file=loops.js`, with either `--target-api-version=12 --target-api-sub-version=beta3`
or `--target-api-version=18`, and with `--opt-level=0`, `--opt-level=1` or `--opt-level=2`.
`manifest.json` pins the compiler, source, and six compiled inputs.

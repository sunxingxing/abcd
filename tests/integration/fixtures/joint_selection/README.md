# Joint selected-value ownership fixtures

`manifest.json` records the pinned DevEco es2abc SHA-256, exact commands,
source hashes and ABC hashes. Sources are Node oracles, never engine inputs.
Each export is compiled separately so a refused member cannot hide the measured
recovery status of another fixture. The suite retains O0, O1 and default ABCs.

The four boolean fixtures exercise receiver identity, saved callees, falsy
values and exceptions across 84,000 Node comparisons. The harness also checks
that receiver and logical-operator mutations change the observations.

The three optional/nullish fixtures receive syntax and publication checks at
each compiler setting. The separate `nullish_call_values_source_test` checks
their runtime behavior alongside two additional call fixtures.
